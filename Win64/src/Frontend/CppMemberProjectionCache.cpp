#include "nativesharp/Frontend/CppMemberProjectionCache.h"
#include "../Basic/PhaseCounters.h"
#include "nativesharp/Basic/Sha256.h"
#include "nativesharp/Basic/Version.h"

#include <algorithm>
#include <atomic>
#include <cctype>
#include <cstdlib>
#include <cstring>
#include <fstream>
#include <mutex>
#include <set>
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

namespace nativesharp::frontend
{
namespace
{
constexpr char kProjMagic[8] = {'N', 'S', 'C', 'M', 'E', 'M', 'P', 'R'};
constexpr char kLibProjMagic[8] = {'N', 'S', 'C', 'L', 'I', 'B', 'M', 'P'};
constexpr char kFuncProjMagic[8] = {'N', 'S', 'C', 'F', 'N', 'P', 'R', 'J'};
constexpr char kGlobProjMagic[8] = {'N', 'S', 'C', 'G', 'L', 'P', 'R', 'J'};
constexpr std::uint32_t kProjSchema = 7;
constexpr std::uint32_t kLibProjSchema = 2;
std::atomic<std::uint64_t> gProjTempOrdinal{0};

std::string pathToUtf8(const std::filesystem::path& p)
{
    const auto u8 = p.lexically_normal().generic_u8string();
    return std::string(reinterpret_cast<const char*>(u8.data()), u8.size());
}

std::filesystem::path pathFromUtf8(std::string_view s)
{
    return std::filesystem::path(std::u8string(reinterpret_cast<const char8_t*>(s.data()), s.size()));
}

void pushDouble(std::vector<std::uint8_t>& out, double v)
{
    std::uint64_t bits = 0;
    std::memcpy(&bits, &v, sizeof(bits));
    for (unsigned i = 0; i < 8; ++i)
    {
        out.push_back(static_cast<std::uint8_t>((bits >> (i * 8)) & 0xFFU));
    }
}

void pushU8(std::vector<std::uint8_t>& out, std::uint8_t v)
{
    out.push_back(v);
}

void pushBool(std::vector<std::uint8_t>& out, bool v)
{
    out.push_back(v ? 1U : 0U);
}

void pushU32(std::vector<std::uint8_t>& out, std::uint32_t v)
{
    for (unsigned i = 0; i < 4; ++i)
    {
        out.push_back(static_cast<std::uint8_t>((v >> (i * 8)) & 0xFFU));
    }
}

void pushU64(std::vector<std::uint8_t>& out, std::uint64_t v)
{
    for (unsigned i = 0; i < 8; ++i)
    {
        out.push_back(static_cast<std::uint8_t>((v >> (i * 8)) & 0xFFU));
    }
}

void pushStr(std::vector<std::uint8_t>& out, std::string_view s)
{
    pushU32(out, static_cast<std::uint32_t>(s.size()));
    out.insert(out.end(), s.begin(), s.end());
}

void pushOptStr(std::vector<std::uint8_t>& out, const std::optional<std::string>& s)
{
    if (!s)
    {
        pushU8(out, 0);
        return;
    }
    pushU8(out, 1);
    pushStr(out, *s);
}

void pushOptU64(std::vector<std::uint8_t>& out, const std::optional<std::uint64_t>& v)
{
    if (!v)
    {
        pushU8(out, 0);
        return;
    }
    pushU8(out, 1);
    pushU64(out, *v);
}

void pushOptBool(std::vector<std::uint8_t>& out, const std::optional<bool>& v)
{
    if (!v)
    {
        pushU8(out, 0);
        return;
    }
    pushU8(out, 1);
    pushBool(out, *v);
}

void pushStrVec(std::vector<std::uint8_t>& out, const std::vector<std::string>& vec)
{
    pushU32(out, static_cast<std::uint32_t>(vec.size()));
    for (const auto& s : vec)
    {
        pushStr(out, s);
    }
}

void pushBoolVec(std::vector<std::uint8_t>& out, const std::vector<bool>& vec)
{
    pushU32(out, static_cast<std::uint32_t>(vec.size()));
    for (const bool b : vec)
    {
        pushBool(out, b);
    }
}

void pushU8Vec(std::vector<std::uint8_t>& out, const std::vector<std::uint8_t>& vec)
{
    pushU32(out, static_cast<std::uint32_t>(vec.size()));
    out.insert(out.end(), vec.begin(), vec.end());
}

void pushPassKindVec(std::vector<std::uint8_t>& out, const std::vector<ParameterPassKind>& vec)
{
    pushU32(out, static_cast<std::uint32_t>(vec.size()));
    for (const auto k : vec)
    {
        pushU8(out, static_cast<std::uint8_t>(k));
    }
}

class BinaryReader final
{
public:
    BinaryReader(const std::uint8_t* data, std::size_t size) noexcept : cur_(data), end_(data + size)
    {
    }

    std::size_t rem() const noexcept
    {
        return static_cast<std::size_t>(end_ - cur_);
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

    bool u8(std::uint8_t& v) noexcept
    {
        if (rem() < 1)
        {
            return false;
        }
        v = *cur_++;
        return true;
    }

    bool flag(bool& v) noexcept
    {
        std::uint8_t b = 0;
        if (!u8(b))
        {
            return false;
        }
        v = b != 0;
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

    bool f64(double& v) noexcept
    {
        std::uint64_t bits = 0;
        if (!u64(bits))
        {
            return false;
        }
        std::memcpy(&v, &bits, sizeof(v));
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

    bool optU64(std::optional<std::uint64_t>& out)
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
        std::uint64_t v = 0;
        if (!u64(v))
        {
            return false;
        }
        out = v;
        return true;
    }

    bool optBool(std::optional<bool>& out)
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
        bool v = false;
        if (!flag(v))
        {
            return false;
        }
        out = v;
        return true;
    }

    bool strVec(std::vector<std::string>& out)
    {
        std::uint32_t n = 0;
        if (!u32(n) || n > rem() / 4 + 1)
        {
            return false;
        }
        out.resize(n);
        for (std::uint32_t i = 0; i < n; ++i)
        {
            if (!str(out[i]))
            {
                return false;
            }
        }
        return true;
    }

    bool boolVec(std::vector<bool>& out)
    {
        std::uint32_t n = 0;
        if (!u32(n) || n > rem())
        {
            return false;
        }
        out.resize(n);
        for (std::uint32_t i = 0; i < n; ++i)
        {
            bool b = false;
            if (!flag(b))
            {
                return false;
            }
            out[i] = b;
        }
        return true;
    }

    bool u8Vec(std::vector<std::uint8_t>& out)
    {
        std::uint32_t n = 0;
        if (!u32(n) || n > rem())
        {
            return false;
        }
        out.resize(n);
        if (n > 0)
        {
            std::memcpy(out.data(), cur_, n);
        }
        cur_ += n;
        return true;
    }

    bool passKindVec(std::vector<ParameterPassKind>& out)
    {
        std::uint32_t n = 0;
        if (!u32(n) || n > rem())
        {
            return false;
        }
        out.resize(n);
        for (std::uint32_t i = 0; i < n; ++i)
        {
            std::uint8_t b = 0;
            if (!u8(b))
            {
                return false;
            }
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
        pushBoolVec(body, m.parameterOwned);
        pushBool(body, m.isExplicit);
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
        for (const auto s : f.cppArrayElementStrides)
        {
            pushU64(body, s);
        }
        pushU32(body, static_cast<std::uint32_t>(f.cppArrayPhysicalLayouts.size()));
        for (const auto& [sz, al] : f.cppArrayPhysicalLayouts)
        {
            pushU64(body, sz);
            pushU64(body, al);
        }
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
        pushBool(body, f.hasConstantValue);
        if (f.hasConstantValue)
        {
            pushU8(body, f.constantKind);
            pushU64(body, f.constantIntegerBits);
            std::uint64_t dblBits = 0;
            std::memcpy(&dblBits, &f.constantFloating, sizeof(dblBits));
            pushU64(body, dblBits);
            pushBool(body, f.constantBoolean);
        }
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

bool deserializeBundle(std::span<const std::uint8_t> data, std::string_view expectedKeyHex,
                       CppMemberProjectionBundle& out)
{
    BinaryReader r(data.data(), data.size());
    std::uint8_t magic[8]{};
    std::uint32_t schema = 0;
    std::string storedKey;
    basic::Sha256Digest storedHash{};
    if (!r.bytes(magic, 8) || std::memcmp(magic, kProjMagic, 8) != 0)
    {
        return false;
    }
    if (!r.u32(schema) || schema != kProjSchema)
    {
        return false;
    }
    if (!r.str(storedKey) || storedKey != expectedKeyHex)
    {
        return false;
    }
    if (!r.bytes(storedHash.data(), storedHash.size()))
    {
        return false;
    }

    const std::size_t bodyOffset = data.size() - r.rem();
    const auto actualHash = basic::sha256(data.subspan(bodyOffset));
    if (actualHash != storedHash)
    {
        return false;
    }

    CppMemberProjectionBundle b;
    std::uint32_t count = 0;

    if (!r.u32(count))
    {
        return false;
    }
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
            !r.flag(m.templateSpecialization) || !r.boolVec(m.parameterPointeeWideCharacter) ||
            !r.boolVec(m.parameterOwned) || !r.flag(m.isExplicit))
        {
            return false;
        }
        m.projectOrdinal = static_cast<std::size_t>(ord);
        m.kind = static_cast<CppImportedLifetimeKind>(kind);
        m.accessibility = static_cast<ClassMemberAccessibility>(acc);
    }

    if (!r.u32(count))
    {
        return false;
    }
    b.instanceMethods.resize(count);
    for (std::uint32_t i = 0; i < count; ++i)
    {
        auto& m = b.instanceMethods[i];
        std::uint64_t ord = 0;
        std::uint8_t acc = 0;
        if (!r.u64(ord) || !r.str(m.ownerIdentityKey) || !r.str(m.name) || !r.str(m.externalSymbol) ||
            !r.str(m.returnTypeKey) || !r.strVec(m.parameterTypeKeys) || !r.flag(m.receiverConst) ||
            !r.flag(m.dllImport) || !r.flag(m.returnPointeeReadonly) || !r.boolVec(m.parameterPointeeReadonly) ||
            !r.u8Vec(m.objectSizeModes) || !r.flag(m.sharedExternalSymbolVerified) ||
            !r.passKindVec(m.parameterPassKinds) || !r.flag(m.returnsReference) ||
            !r.flag(m.returnsReadonlyReference) || !r.flag(m.constructedResult) || !r.u8(acc) ||
            !r.strVec(m.cppParameterSpellings) || !r.str(m.cppSignatureSuffix) || !r.str(m.cppDeclarationSpelling) ||
            !r.boolVec(m.parameterRvalueReferences) || !r.flag(m.isDeleted) || !r.flag(m.receiverRvalue) ||
            !r.boolVec(m.parameterPointeeWideCharacter))
        {
            return false;
        }
        m.projectOrdinal = static_cast<std::size_t>(ord);
        m.accessibility = static_cast<ClassMemberAccessibility>(acc);
    }

    if (!r.u32(count))
    {
        return false;
    }
    b.instanceFields.resize(count);
    for (std::uint32_t i = 0; i < count; ++i)
    {
        auto& f = b.instanceFields[i];
        std::uint64_t ord = 0;
        std::uint32_t strideCount = 0, physCount = 0;
        std::uint8_t acc = 0;
        if (!r.u64(ord) || !r.str(f.ownerIdentityKey) || !r.str(f.name) || !r.str(f.typeKey) || !r.u64(f.byteOffset) ||
            !r.flag(f.isConst) || !r.flag(f.isVolatile) || !r.flag(f.pointeeReadonly) || !r.u64(f.byteSize) ||
            !r.u64(f.byteAlignment) || !r.optBool(f.microsoftVolatileSemantics) || !r.optStr(f.clangUsr) ||
            !r.optU64(f.bitOffset) || !r.optU64(f.bitWidth) || !r.flag(f.isAnonymousCarrier) ||
            !r.flag(f.pointeeVolatile) || !r.flag(f.pointeeAtomic) || !r.u32(strideCount))
        {
            return false;
        }
        f.projectOrdinal = static_cast<std::size_t>(ord);
        f.cppArrayElementStrides.resize(strideCount);
        for (std::uint32_t s = 0; s < strideCount; ++s)
        {
            if (!r.u64(f.cppArrayElementStrides[s]))
            {
                return false;
            }
        }
        if (!r.u32(physCount))
        {
            return false;
        }
        f.cppArrayPhysicalLayouts.resize(physCount);
        for (std::uint32_t p = 0; p < physCount; ++p)
        {
            if (!r.u64(f.cppArrayPhysicalLayouts[p].first) || !r.u64(f.cppArrayPhysicalLayouts[p].second))
            {
                return false;
            }
        }
        if (!r.u8(acc) || !r.optStr(f.notImportedReason) || !r.u8(f.pointerLevelQualifiers) ||
            !r.flag(f.atomicStorage) || !r.optU64(f.volatileUnitByteOffset) || !r.optU64(f.volatileUnitBitOffset) ||
            !r.optU64(f.volatileUnitBytes))
        {
            return false;
        }
        f.accessibility = static_cast<ClassMemberAccessibility>(acc);
    }

    if (!r.u32(count))
    {
        return false;
    }
    b.staticMethods.resize(count);
    for (std::uint32_t i = 0; i < count; ++i)
    {
        auto& m = b.staticMethods[i];
        std::uint64_t ord = 0;
        std::uint8_t acc = 0;
        if (!r.u64(ord) || !r.str(m.ownerIdentityKey) || !r.str(m.name) || !r.str(m.externalSymbol) ||
            !r.str(m.returnTypeKey) || !r.strVec(m.parameterTypeKeys) || !r.flag(m.dllImport) ||
            !r.flag(m.returnPointeeReadonly) || !r.boolVec(m.parameterPointeeReadonly) || !r.u8Vec(m.objectSizeModes) ||
            !r.flag(m.sharedExternalSymbolVerified) || !r.u8(acc) || !r.strVec(m.cppParameterSpellings) ||
            !r.str(m.cppSignatureSuffix) || !r.str(m.cppDeclarationSpelling) || !r.passKindVec(m.parameterPassKinds) ||
            !r.flag(m.returnsReference) || !r.flag(m.returnsReadonlyReference) || !r.flag(m.constructedResult) ||
            !r.boolVec(m.parameterRvalueReferences) || !r.boolVec(m.parameterPointeeWideCharacter))
        {
            return false;
        }
        m.projectOrdinal = static_cast<std::size_t>(ord);
        m.accessibility = static_cast<ClassMemberAccessibility>(acc);
    }

    if (!r.u32(count))
    {
        return false;
    }
    b.staticFields.resize(count);
    for (std::uint32_t i = 0; i < count; ++i)
    {
        auto& f = b.staticFields[i];
        std::uint64_t ord = 0;
        std::uint8_t acc = 0;
        if (!r.u64(ord) || !r.str(f.ownerIdentityKey) || !r.str(f.name) || !r.str(f.externalSymbol) ||
            !r.str(f.typeKey) || !r.flag(f.isConst) || !r.flag(f.isVolatile) || !r.flag(f.dllImport) ||
            !r.flag(f.pointeeReadonly) || !r.u8(acc) || !r.flag(f.threadLocal) || !r.flag(f.tlsOnDemand) ||
            !r.flag(f.referenceStorage) || !r.flag(f.sharedExternalSymbolVerified) || !r.flag(f.hasConstantValue))
        {
            return false;
        }
        if (f.hasConstantValue)
        {
            std::uint64_t dblBits = 0;
            if (!r.u8(f.constantKind) || !r.u64(f.constantIntegerBits) || !r.u64(dblBits) || !r.flag(f.constantBoolean))
            {
                return false;
            }
            std::memcpy(&f.constantFloating, &dblBits, sizeof(f.constantFloating));
        }
        f.projectOrdinal = static_cast<std::size_t>(ord);
        f.accessibility = static_cast<ClassMemberAccessibility>(acc);
    }

    if (r.rem() != 0)
    {
        return false;
    }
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
        if (it == entries_.end())
        {
            return false;
        }
        out = it->second;
        return true;
    }

    void put(std::string key, CppMemberProjectionBundle bundle)
    {
        std::lock_guard lock(mutex_);
        if (entries_.size() >= 16)
        {
            entries_.clear();
        }
        entries_.insert_or_assign(std::move(key), std::move(bundle));
    }

    bool findFunctions(const std::string& key, CppFunctionProjectionBundle& out)
    {
        std::lock_guard lock(mutex_);
        const auto it = functionEntries_.find(key);
        if (it == functionEntries_.end())
        {
            return false;
        }
        out = it->second;
        return true;
    }

    void putFunctions(std::string key, CppFunctionProjectionBundle bundle)
    {
        std::lock_guard lock(mutex_);
        if (functionEntries_.size() >= 16)
        {
            functionEntries_.clear();
        }
        functionEntries_.insert_or_assign(std::move(key), std::move(bundle));
    }

    bool findGlobals(const std::string& key, CppGlobalProjectionBundle& out)
    {
        std::lock_guard lock(mutex_);
        const auto it = globalEntries_.find(key);
        if (it == globalEntries_.end())
        {
            return false;
        }
        out = it->second;
        return true;
    }

    void putGlobals(std::string key, CppGlobalProjectionBundle bundle)
    {
        std::lock_guard lock(mutex_);
        if (globalEntries_.size() >= 16)
        {
            globalEntries_.clear();
        }
        globalEntries_.insert_or_assign(std::move(key), std::move(bundle));
    }

    bool findLibrary(const std::string& key, CppLibraryMemberProjectionEntry& out)
    {
        std::lock_guard lock(mutex_);
        const auto it = libraryEntries_.find(key);
        if (it == libraryEntries_.end())
        {
            return false;
        }
        out = it->second;
        return true;
    }

    void putLibrary(std::string key, CppLibraryMemberProjectionEntry entry)
    {
        std::lock_guard lock(mutex_);
        if (libraryEntries_.size() >= 64)
        {
            libraryEntries_.clear();
        }
        libraryEntries_.insert_or_assign(std::move(key), std::move(entry));
    }

private:
    std::mutex mutex_;
    std::unordered_map<std::string, CppMemberProjectionBundle> entries_;
    std::unordered_map<std::string, CppLibraryMemberProjectionEntry> libraryEntries_;
    std::unordered_map<std::string, CppFunctionProjectionBundle> functionEntries_;
    std::unordered_map<std::string, CppGlobalProjectionBundle> globalEntries_;
};

std::filesystem::path libraryProjectionFilePath(const CppLibraryMemberProjectionKey& key)
{
    return key.libraryDir / ("projection-members-" + key.digestHex.substr(0, 16) + ".nscppproj");
}

void pushImportedTypeDescriptor(std::vector<std::uint8_t>& bytes, const CppImportedTypeDeclaration& t)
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
    else
    {
        pushU8(bytes, 0);
    }
    if (t.memberAccessLayout)
    {
        pushU8(bytes, 1);
        pushU64(bytes, t.memberAccessLayout->sizeBytes);
        pushU64(bytes, t.memberAccessLayout->alignmentBytes);
    }
    else
    {
        pushU8(bytes, 0);
    }
    if (t.enumBase)
    {
        pushU8(bytes, 1);
        pushU32(bytes, static_cast<std::uint32_t>(t.enumBase->token));
        pushStr(bytes, t.enumBase->name);
    }
    else
    {
        pushU8(bytes, 0);
    }
    pushStrVec(bytes, t.cppInterfaceMethods);
    pushStrVec(bytes, t.cppInterfacePureMethods);
    pushStrVec(bytes, t.cppInterfacePureOverloads);
    pushBool(bytes, t.cppInterfaceDestructor);
    pushBool(bytes, t.cppInterfaceDefaultConstructible);
}

std::vector<std::uint8_t> serializeLibraryEntry(const std::string& keyHex, const CppLibraryMemberProjectionEntry& e)
{
    const auto bundleBytes = serializeBundle(keyHex, e.bundle);
    std::vector<std::uint8_t> body;
    body.reserve(bundleBytes.size() + e.referencedTypeDigests.size() * 96 + e.sharedRecordPeers.size() * 64 +
                 e.ownedTypeKeys.size() * 48 + 32);
    pushU32(body, static_cast<std::uint32_t>(e.sharedRecordPeers.size()));
    for (const auto& p : e.sharedRecordPeers)
    {
        pushU64(body, p.peerProjectOrdinal);
        pushU64(body, p.peerReferenceIndex);
        pushStr(body, p.qualifiedName);
        pushU64(body, p.digest);
    }
    pushStrVec(body, e.ownedTypeKeys);
    pushU32(body, static_cast<std::uint32_t>(e.referencedTypeDigests.size()));
    for (const auto& [tKey, tDigest] : e.referencedTypeDigests)
    {
        pushStr(body, tKey);
        pushStr(body, tDigest);
    }
    pushU32(body, static_cast<std::uint32_t>(bundleBytes.size()));
    body.insert(body.end(), bundleBytes.begin(), bundleBytes.end());

    const auto bodyHash = basic::sha256(body);
    std::vector<std::uint8_t> out;
    out.reserve(8 + 4 + 4 + keyHex.size() + 32 + body.size());
    out.insert(out.end(), std::begin(kLibProjMagic), std::end(kLibProjMagic));
    pushU32(out, kLibProjSchema);
    pushStr(out, keyHex);
    out.insert(out.end(), bodyHash.begin(), bodyHash.end());
    out.insert(out.end(), body.begin(), body.end());
    return out;
}

bool deserializeLibraryEntry(std::span<const std::uint8_t> data, std::string_view expectedKeyHex,
                             CppLibraryMemberProjectionEntry& out)
{
    BinaryReader r(data.data(), data.size());
    std::uint8_t magic[8]{};
    std::uint32_t schema = 0;
    std::string storedKey;
    basic::Sha256Digest storedHash{};
    if (!r.bytes(magic, 8) || std::memcmp(magic, kLibProjMagic, 8) != 0)
    {
        return false;
    }
    if (!r.u32(schema) || schema != kLibProjSchema)
    {
        return false;
    }
    if (!r.str(storedKey) || storedKey != expectedKeyHex)
    {
        return false;
    }
    if (!r.bytes(storedHash.data(), storedHash.size()))
    {
        return false;
    }
    const std::size_t bodyOffset = data.size() - r.rem();
    if (basic::sha256(data.subspan(bodyOffset)) != storedHash)
    {
        return false;
    }

    CppLibraryMemberProjectionEntry entry;
    std::uint32_t peerCount = 0, depCount = 0, bundleSize = 0;
    if (!r.u32(peerCount) || peerCount > r.rem())
    {
        return false;
    }
    entry.sharedRecordPeers.resize(peerCount);
    for (std::uint32_t i = 0; i < peerCount; ++i)
    {
        auto& p = entry.sharedRecordPeers[i];
        std::uint64_t pProj = 0, pRef = 0;
        if (!r.u64(pProj) || !r.u64(pRef) || !r.str(p.qualifiedName) || !r.u64(p.digest))
        {
            return false;
        }
        p.peerProjectOrdinal = static_cast<std::size_t>(pProj);
        p.peerReferenceIndex = static_cast<std::size_t>(pRef);
    }
    if (!r.strVec(entry.ownedTypeKeys))
    {
        return false;
    }
    if (!r.u32(depCount) || depCount > r.rem())
    {
        return false;
    }
    entry.referencedTypeDigests.resize(depCount);
    for (std::uint32_t i = 0; i < depCount; ++i)
    {
        if (!r.str(entry.referencedTypeDigests[i].first) || !r.str(entry.referencedTypeDigests[i].second))
        {
            return false;
        }
    }
    if (!r.u32(bundleSize) || r.rem() != bundleSize)
    {
        return false;
    }
    const std::size_t bundleOffset = data.size() - r.rem();
    if (!deserializeBundle(data.subspan(bundleOffset, bundleSize), expectedKeyHex, entry.bundle))
    {
        return false;
    }
    out = std::move(entry);
    return true;
}

void collectTypeKeyReferences(std::string_view key, std::set<std::string>& out)
{
    if (key.empty())
    {
        return;
    }
    if (key.starts_with("type:"))
    {
        key.remove_prefix(5);
    }
    while (!key.empty() && (key.back() == '*' || key.back() == '&'))
    {
        key.remove_suffix(1);
    }
    while (key.ends_with("[]"))
    {
        key.remove_suffix(2);
    }
    // Fixed array suffix like [4]
    while (!key.empty() && key.back() == ']')
    {
        const auto open = key.rfind('[');
        if (open == std::string_view::npos)
        {
            break;
        }
        key = key.substr(0, open);
    }
    if (!key.empty())
    {
        out.emplace(key);
    }
}

std::filesystem::path projectionFilePath(const CppMemberProjectionCacheKey& key)
{
    return key.projectionsDir / ("members-" + key.digestHex.substr(0, 16) + ".nscppproj");
}

std::filesystem::path functionsProjectionFilePath(const CppMemberProjectionCacheKey& key)
{
    return key.projectionsDir / ("functions-" + key.digestHex.substr(0, 16) + ".nscppproj");
}

std::filesystem::path globalsProjectionFilePath(const CppMemberProjectionCacheKey& key)
{
    return key.projectionsDir / ("globals-" + key.digestHex.substr(0, 16) + ".nscppproj");
}

void pushAbiType(std::vector<std::uint8_t>& out, const interop::abi_plan::Type& t)
{
    pushU8(out, static_cast<std::uint8_t>(t.kind));
    pushU64(out, t.widthOrCount);
    pushBool(out, t.packed);
    pushU32(out, static_cast<std::uint32_t>(t.elements.size()));
    for (const auto& el : t.elements)
    {
        pushAbiType(out, el);
    }
}

bool readAbiType(BinaryReader& r, interop::abi_plan::Type& t, unsigned depth = 0)
{
    if (depth > 32)
    {
        return false;
    }
    std::uint8_t kind = 0;
    std::uint32_t count = 0;
    if (!r.u8(kind) || !r.u64(t.widthOrCount) || !r.flag(t.packed) || !r.u32(count))
    {
        return false;
    }
    t.kind = static_cast<interop::abi_plan::TypeKind>(kind);
    if (count > r.rem())
    {
        return false;
    }
    t.elements.resize(count);
    for (std::uint32_t i = 0; i < count; ++i)
    {
        if (!readAbiType(r, t.elements[i], depth + 1))
        {
            return false;
        }
    }
    return true;
}

void pushAbiLogical(std::vector<std::uint8_t>& out, const interop::abi_plan::LogicalValue& v)
{
    pushU8(out, static_cast<std::uint8_t>(v.passing));
    if (v.coercion)
    {
        pushU8(out, 1);
        pushAbiType(out, *v.coercion);
    }
    else
    {
        pushU8(out, 0);
    }
    pushU64(out, v.offset);
    pushU64(out, v.alignment);
    pushU64(out, v.firstPhysical);
    pushU64(out, v.physicalCount);
    pushBool(out, v.flatten);
    pushBool(out, v.byValue);
    pushBool(out, v.signExtend);
    pushBool(out, v.zeroExtend);
    pushU32(out, static_cast<std::uint32_t>(v.expandedOffsets.size()));
    for (const auto off : v.expandedOffsets)
    {
        pushU64(out, off);
    }
}

bool readAbiLogical(BinaryReader& r, interop::abi_plan::LogicalValue& v)
{
    std::uint8_t passing = 0, hasCoercion = 0;
    std::uint32_t expCount = 0;
    if (!r.u8(passing) || !r.u8(hasCoercion))
    {
        return false;
    }
    v.passing = static_cast<interop::abi_plan::Passing>(passing);
    if (hasCoercion)
    {
        interop::abi_plan::Type t;
        if (!readAbiType(r, t))
        {
            return false;
        }
        v.coercion = std::move(t);
    }
    if (!r.u64(v.offset) || !r.u64(v.alignment) || !r.u64(v.firstPhysical) || !r.u64(v.physicalCount) ||
        !r.flag(v.flatten) || !r.flag(v.byValue) || !r.flag(v.signExtend) || !r.flag(v.zeroExtend) ||
        !r.u32(expCount) || expCount > r.rem() / 8 + 1)
    {
        return false;
    }
    v.expandedOffsets.resize(expCount);
    for (std::uint32_t i = 0; i < expCount; ++i)
    {
        if (!r.u64(v.expandedOffsets[i]))
        {
            return false;
        }
    }
    return true;
}

void pushAbiPlan(std::vector<std::uint8_t>& out, const std::shared_ptr<const interop::abi_plan::Plan>& plan)
{
    if (!plan)
    {
        pushU8(out, 0);
        return;
    }
    pushU8(out, 1);
    pushStr(out, plan->symbol);
    pushStr(out, plan->targetTriple);
    pushStr(out, plan->dataLayout);
    pushU32(out, plan->callingConvention);
    pushBool(out, plan->variadic);
    pushBool(out, plan->returnSignExtend);
    pushBool(out, plan->returnZeroExtend);
    pushAbiType(out, plan->physicalReturn);
    pushAbiLogical(out, plan->logicalReturn);
    pushU32(out, static_cast<std::uint32_t>(plan->logicalParameters.size()));
    for (const auto& lp : plan->logicalParameters)
    {
        pushAbiLogical(out, lp);
    }
    pushU32(out, static_cast<std::uint32_t>(plan->physicalParameters.size()));
    for (const auto& pp : plan->physicalParameters)
    {
        pushAbiType(out, pp.type);
        if (pp.pointee)
        {
            pushU8(out, 1);
            pushAbiType(out, *pp.pointee);
        }
        else
        {
            pushU8(out, 0);
        }
        pushU64(out, pp.alignment);
        pushBool(out, pp.structureReturn);
        pushBool(out, pp.byValue);
        pushBool(out, pp.signExtend);
        pushBool(out, pp.zeroExtend);
        pushBool(out, pp.inRegister);
        pushBool(out, pp.noAlias);
    }
    pushU8Vec(out, plan->objectSizeAfter);
}

bool readAbiPlan(BinaryReader& r, std::shared_ptr<const interop::abi_plan::Plan>& out)
{
    std::uint8_t has = 0;
    if (!r.u8(has))
    {
        return false;
    }
    if (!has)
    {
        out.reset();
        return true;
    }
    auto plan = std::make_shared<interop::abi_plan::Plan>();
    std::uint32_t cc = 0, lpCount = 0, ppCount = 0;
    if (!r.str(plan->symbol) || !r.str(plan->targetTriple) || !r.str(plan->dataLayout) || !r.u32(cc) ||
        !r.flag(plan->variadic) || !r.flag(plan->returnSignExtend) || !r.flag(plan->returnZeroExtend) ||
        !readAbiType(r, plan->physicalReturn) || !readAbiLogical(r, plan->logicalReturn) || !r.u32(lpCount) ||
        lpCount > r.rem())
    {
        return false;
    }
    plan->callingConvention = cc;
    plan->logicalParameters.resize(lpCount);
    for (std::uint32_t i = 0; i < lpCount; ++i)
    {
        if (!readAbiLogical(r, plan->logicalParameters[i]))
        {
            return false;
        }
    }
    if (!r.u32(ppCount) || ppCount > r.rem())
    {
        return false;
    }
    plan->physicalParameters.resize(ppCount);
    for (std::uint32_t i = 0; i < ppCount; ++i)
    {
        auto& pp = plan->physicalParameters[i];
        std::uint8_t hasPointee = 0;
        if (!readAbiType(r, pp.type) || !r.u8(hasPointee))
        {
            return false;
        }
        if (hasPointee)
        {
            interop::abi_plan::Type pt;
            if (!readAbiType(r, pt))
            {
                return false;
            }
            pp.pointee = std::move(pt);
        }
        if (!r.u64(pp.alignment) || !r.flag(pp.structureReturn) || !r.flag(pp.byValue) || !r.flag(pp.signExtend) ||
            !r.flag(pp.zeroExtend) || !r.flag(pp.inRegister) || !r.flag(pp.noAlias))
        {
            return false;
        }
    }
    if (!r.u8Vec(plan->objectSizeAfter))
    {
        return false;
    }
    out = std::move(plan);
    return true;
}

void pushCppType(std::vector<std::uint8_t>& out, const interop::CppType& t)
{
    pushU8(out, static_cast<std::uint8_t>(t.kind));
    pushStr(out, t.spelling);
    pushStr(out, t.canonicalSpelling);
    pushStr(out, t.unqualifiedCanonicalSpelling);
    pushBool(out, t.isConst);
    pushBool(out, t.isVolatile);
    pushBool(out, t.isRestrict);
    pushOptU64(out, t.sizeBits);
    pushOptU64(out, t.alignmentBits);
    pushOptU64(out, t.arrayCount);
    pushBool(out, t.isIncompleteArray);
    if (t.recordIdentity)
    {
        pushU8(out, 1);
        pushStr(out, t.recordIdentity->name);
        pushStrVec(out, t.recordIdentity->namespaceSegments);
        pushStrVec(out, t.recordIdentity->containingRecords);
        pushBool(out, t.recordIdentity->anonymousContext);
        pushBool(out, t.recordIdentity->specializationContext);
        pushOptStr(out, t.recordIdentity->clangUsr);
    }
    else
    {
        pushU8(out, 0);
    }
    if (t.enumIdentity)
    {
        pushU8(out, 1);
        pushStr(out, t.enumIdentity->name);
        pushStr(out, t.enumIdentity->qualifiedName);
        pushBool(out, t.enumIdentity->anonymousContext);
        pushOptStr(out, t.enumIdentity->clangUsr);
        pushStrVec(out, t.enumIdentity->containingRecords);
    }
    else
    {
        pushU8(out, 0);
    }
    if (t.enumUnderlying)
    {
        pushU8(out, 1);
        pushCppType(out, *t.enumUnderlying);
    }
    else
    {
        pushU8(out, 0);
    }
    if (t.element)
    {
        pushU8(out, 1);
        pushCppType(out, *t.element);
    }
    else
    {
        pushU8(out, 0);
    }
    if (t.function)
    {
        pushU8(out, 1);
        pushCppType(out, t.function->returnType);
        pushU32(out, static_cast<std::uint32_t>(t.function->parameterTypes.size()));
        for (const auto& p : t.function->parameterTypes)
        {
            pushCppType(out, p);
        }
        pushStr(out, t.function->callingConvention);
        pushBool(out, t.function->variadic);
        pushBool(out, t.function->hasPrototype);
    }
    else
    {
        pushU8(out, 0);
    }
    pushBool(out, t.ieeeBinary64);
    pushBool(out, t.memberPointer);
    if (t.bitIntWidth)
    {
        pushU8(out, 1);
        pushU32(out, *t.bitIntWidth);
    }
    else
    {
        pushU8(out, 0);
    }
    if (t.transparentUnionMembers)
    {
        pushU8(out, 1);
        pushU32(out, static_cast<std::uint32_t>(t.transparentUnionMembers->size()));
        for (const auto& m : *t.transparentUnionMembers)
        {
            pushCppType(out, m);
        }
    }
    else
    {
        pushU8(out, 0);
    }
    pushBool(out, t.wideCharacter);
}

bool readCppType(BinaryReader& r, interop::CppType& t, unsigned depth = 0)
{
    if (depth > 32)
    {
        return false;
    }
    std::uint8_t kind = 0, flag = 0;
    if (!r.u8(kind) || !r.str(t.spelling) || !r.str(t.canonicalSpelling) || !r.str(t.unqualifiedCanonicalSpelling) ||
        !r.flag(t.isConst) || !r.flag(t.isVolatile) || !r.flag(t.isRestrict) || !r.optU64(t.sizeBits) ||
        !r.optU64(t.alignmentBits) || !r.optU64(t.arrayCount) || !r.flag(t.isIncompleteArray))
    {
        return false;
    }
    t.kind = static_cast<interop::CppTypeKind>(kind);
    if (!r.u8(flag))
    {
        return false;
    }
    if (flag)
    {
        interop::CppRecordTypeIdentity rid;
        if (!r.str(rid.name) || !r.strVec(rid.namespaceSegments) || !r.strVec(rid.containingRecords) ||
            !r.flag(rid.anonymousContext) || !r.flag(rid.specializationContext) || !r.optStr(rid.clangUsr))
        {
            return false;
        }
        t.recordIdentity = std::move(rid);
    }
    if (!r.u8(flag))
    {
        return false;
    }
    if (flag)
    {
        interop::CppEnumTypeIdentity eid;
        if (!r.str(eid.name) || !r.str(eid.qualifiedName) || !r.flag(eid.anonymousContext) || !r.optStr(eid.clangUsr) ||
            !r.strVec(eid.containingRecords))
        {
            return false;
        }
        t.enumIdentity = std::move(eid);
    }
    if (!r.u8(flag))
    {
        return false;
    }
    if (flag)
    {
        auto u = std::make_shared<interop::CppType>();
        if (!readCppType(r, *u, depth + 1))
        {
            return false;
        }
        t.enumUnderlying = std::move(u);
    }
    if (!r.u8(flag))
    {
        return false;
    }
    if (flag)
    {
        auto el = std::make_shared<interop::CppType>();
        if (!readCppType(r, *el, depth + 1))
        {
            return false;
        }
        t.element = std::move(el);
    }
    if (!r.u8(flag))
    {
        return false;
    }
    if (flag)
    {
        auto fn = std::make_shared<interop::CppFunctionType>();
        std::uint32_t pCount = 0;
        if (!readCppType(r, fn->returnType, depth + 1) || !r.u32(pCount) || pCount > r.rem())
        {
            return false;
        }
        fn->parameterTypes.resize(pCount);
        for (std::uint32_t i = 0; i < pCount; ++i)
        {
            if (!readCppType(r, fn->parameterTypes[i], depth + 1))
            {
                return false;
            }
        }
        if (!r.str(fn->callingConvention) || !r.flag(fn->variadic) || !r.flag(fn->hasPrototype))
        {
            return false;
        }
        t.function = std::move(fn);
    }
    if (!r.flag(t.ieeeBinary64) || !r.flag(t.memberPointer) || !r.u8(flag))
    {
        return false;
    }
    if (flag)
    {
        std::uint32_t w = 0;
        if (!r.u32(w))
        {
            return false;
        }
        t.bitIntWidth = w;
    }
    if (!r.u8(flag))
    {
        return false;
    }
    if (flag)
    {
        std::uint32_t mCount = 0;
        if (!r.u32(mCount) || mCount > r.rem())
        {
            return false;
        }
        auto members = std::make_shared<std::vector<interop::CppType>>(mCount);
        for (std::uint32_t i = 0; i < mCount; ++i)
        {
            if (!readCppType(r, (*members)[i], depth + 1))
            {
                return false;
            }
        }
        t.transparentUnionMembers = std::move(members);
    }
    return r.flag(t.wideCharacter);
}

void pushSourcePoint(std::vector<std::uint8_t>& out, const std::optional<interop::CppSourcePoint>& pt)
{
    if (!pt)
    {
        pushU8(out, 0);
        return;
    }
    pushU8(out, 1);
    pushStr(out, pathToUtf8(pt->file));
    pushU32(out, pt->line);
    pushU32(out, pt->column);
}

bool readSourcePoint(BinaryReader& r, std::optional<interop::CppSourcePoint>& pt)
{
    std::uint8_t has = 0;
    if (!r.u8(has))
    {
        return false;
    }
    if (!has)
    {
        pt.reset();
        return true;
    }
    std::string file;
    std::uint32_t line = 0, col = 0;
    if (!r.str(file) || !r.u32(line) || !r.u32(col))
    {
        return false;
    }
    pt = interop::CppSourcePoint{pathFromUtf8(file), line, col};
    return true;
}

void pushCppFunctionDecl(std::vector<std::uint8_t>& out, const interop::CppFunctionDeclaration& fn)
{
    pushStr(out, fn.name);
    pushStr(out, fn.qualifiedName);
    pushStr(out, fn.canonicalFunctionType);
    pushStr(out, fn.callingConvention);
    pushU8(out, static_cast<std::uint8_t>(fn.languageLinkage));
    pushStr(out, fn.returnTypeSpelling);
    pushStr(out, fn.canonicalReturnTypeSpelling);
    pushCppType(out, fn.returnType);
    pushU32(out, static_cast<std::uint32_t>(fn.parameters.size()));
    for (const auto& p : fn.parameters)
    {
        pushStr(out, p.name);
        pushStr(out, p.typeSpelling);
        pushStr(out, p.canonicalTypeSpelling);
        pushCppType(out, p.type);
        pushBool(out, p.hasDefaultArgument);
        pushBool(out, p.cMacroReference);
        pushBool(out, p.nonNull);
        if (p.objectSizeMode)
        {
            pushU8(out, 1);
            pushU8(out, *p.objectSizeMode);
        }
        else
        {
            pushU8(out, 0);
        }
        pushBool(out, p.objectSizeDynamic);
        pushU8(out, static_cast<std::uint8_t>(p.defaultArgumentKind));
        pushU64(out, p.defaultArgumentBits);
        pushBool(out, p.cppByValueRecord);
    }
    pushBool(out, fn.variadic);
    pushBool(out, fn.externalLinkage);
    pushBool(out, fn.isNonThrowing);
    pushBool(out, fn.dllImport);
    pushBool(out, fn.returnsTwice);
    pushOptStr(out, fn.externalSymbol);
    pushSourcePoint(out, fn.location);
    pushStrVec(out, fn.alternateQualifiedNames);
    pushOptStr(out, fn.clangUsr);
    pushBool(out, fn.hasPrototype);
    pushBool(out, fn.isCStaticInlineDefinition);
    pushBool(out, fn.cppInternalDefinition);
    pushBool(out, fn.templateSpecialization);
    pushStr(out, fn.cMacroWrapper);
    pushAbiPlan(out, fn.abiPlan);
    pushBool(out, fn.isDeleted);
    pushBool(out, fn.cppFactoryResult);
    pushBool(out, fn.cppMemberTemplate);
    pushOptStr(out, fn.cppMemberTemplateOwnerUsr);
    pushOptStr(out, fn.cppByValueDirectSymbol);
    pushBool(out, fn.cppByValueDirectDllImport);
}

bool readCppFunctionDecl(BinaryReader& r, interop::CppFunctionDeclaration& fn)
{
    std::uint8_t linkage = 0;
    std::uint32_t pCount = 0;
    if (!r.str(fn.name) || !r.str(fn.qualifiedName) || !r.str(fn.canonicalFunctionType) ||
        !r.str(fn.callingConvention) || !r.u8(linkage) || !r.str(fn.returnTypeSpelling) ||
        !r.str(fn.canonicalReturnTypeSpelling) || !readCppType(r, fn.returnType) || !r.u32(pCount) || pCount > r.rem())
    {
        return false;
    }
    fn.languageLinkage = static_cast<interop::CppLanguageLinkage>(linkage);
    fn.parameters.resize(pCount);
    for (std::uint32_t i = 0; i < pCount; ++i)
    {
        auto& p = fn.parameters[i];
        std::uint8_t hasOsm = 0, osm = 0, defKind = 0;
        if (!r.str(p.name) || !r.str(p.typeSpelling) || !r.str(p.canonicalTypeSpelling) || !readCppType(r, p.type) ||
            !r.flag(p.hasDefaultArgument) || !r.flag(p.cMacroReference) || !r.flag(p.nonNull) || !r.u8(hasOsm))
        {
            return false;
        }
        if (hasOsm)
        {
            if (!r.u8(osm))
            {
                return false;
            }
            p.objectSizeMode = osm;
        }
        if (!r.flag(p.objectSizeDynamic) || !r.u8(defKind) || !r.u64(p.defaultArgumentBits) ||
            !r.flag(p.cppByValueRecord))
        {
            return false;
        }
        p.defaultArgumentKind = static_cast<interop::CppDefaultArgumentKind>(defKind);
    }
    return r.flag(fn.variadic) && r.flag(fn.externalLinkage) && r.flag(fn.isNonThrowing) && r.flag(fn.dllImport) &&
           r.flag(fn.returnsTwice) && r.optStr(fn.externalSymbol) && readSourcePoint(r, fn.location) &&
           r.strVec(fn.alternateQualifiedNames) && r.optStr(fn.clangUsr) && r.flag(fn.hasPrototype) &&
           r.flag(fn.isCStaticInlineDefinition) && r.flag(fn.cppInternalDefinition) &&
           r.flag(fn.templateSpecialization) && r.str(fn.cMacroWrapper) && readAbiPlan(r, fn.abiPlan) &&
           r.flag(fn.isDeleted) && r.flag(fn.cppFactoryResult) && r.flag(fn.cppMemberTemplate) &&
           r.optStr(fn.cppMemberTemplateOwnerUsr) && r.optStr(fn.cppByValueDirectSymbol) &&
           r.flag(fn.cppByValueDirectDllImport);
}

void pushMethodParameter(std::vector<std::uint8_t>& out, const MethodParameterSymbol& p)
{
    pushStr(out, p.name);
    pushU8(out, static_cast<std::uint8_t>(p.passKind));
    pushStr(out, p.pointeeTypeKey);
    pushStr(out, p.typeKey);
    pushBool(out, p.pointerPointeeReadonly);
    pushBool(out, p.pointerNullable);
    pushBool(out, p.pointerHasProvenance);
    pushU64(out, static_cast<std::uint64_t>(p.pointerKnownAlignment));
    pushU32(out, p.pointerAddressSpace);
    pushU8(out, static_cast<std::uint8_t>(p.ownership));
    pushStr(out, p.lifetimeName);
    pushBool(out, p.isParameterPack);
    pushStr(out, p.parameterPackElementTypeKey);
    pushStr(out, p.ffiLengthParameterName);
    if (p.ffiLengthParameterOrdinal)
    {
        pushU8(out, 1);
        pushU64(out, *p.ffiLengthParameterOrdinal);
    }
    else
    {
        pushU8(out, 0);
    }
    pushBool(out, p.ffiCallback);
    pushBool(out, p.ffiCallbackMayEscape);
    pushBool(out, p.pointerPointeeVolatile);
    pushBool(out, p.cppRvalueReference);
    pushBool(out, p.cppImplicitObject);
    pushBool(out, p.cppPointerPointeeAtomic);
    pushBool(out, p.cppPointerPointeeWideCharacter);
    pushU8(out, p.pointerLevelQualifiers);
    pushStrVec(out, p.cppTransparentUnionAlternatives);
    pushBool(out, p.cppConstReference);
    pushBool(out, p.cppByValueRecord);
    pushStr(out, p.cppRetainedUntil);
    pushBool(out, p.cppTransfer);
}

bool readMethodParameter(BinaryReader& r, MethodParameterSymbol& p)
{
    std::uint8_t pk = 0, own = 0, hasLen = 0;
    std::uint64_t align = 1, lenOrd = 0;
    if (!r.str(p.name) || !r.u8(pk) || !r.str(p.pointeeTypeKey) || !r.str(p.typeKey) ||
        !r.flag(p.pointerPointeeReadonly) || !r.flag(p.pointerNullable) || !r.flag(p.pointerHasProvenance) ||
        !r.u64(align) || !r.u32(p.pointerAddressSpace) || !r.u8(own) || !r.str(p.lifetimeName) ||
        !r.flag(p.isParameterPack) || !r.str(p.parameterPackElementTypeKey) || !r.str(p.ffiLengthParameterName) ||
        !r.u8(hasLen))
    {
        return false;
    }
    p.passKind = static_cast<ParameterPassKind>(pk);
    p.pointerKnownAlignment = static_cast<std::size_t>(align);
    p.ownership = static_cast<sema::OwnershipKind>(own);
    if (hasLen)
    {
        if (!r.u64(lenOrd))
        {
            return false;
        }
        p.ffiLengthParameterOrdinal = static_cast<std::size_t>(lenOrd);
    }
    return r.flag(p.ffiCallback) && r.flag(p.ffiCallbackMayEscape) && r.flag(p.pointerPointeeVolatile) &&
           r.flag(p.cppRvalueReference) && r.flag(p.cppImplicitObject) && r.flag(p.cppPointerPointeeAtomic) &&
           r.flag(p.cppPointerPointeeWideCharacter) && r.u8(p.pointerLevelQualifiers) &&
           r.strVec(p.cppTransparentUnionAlternatives) && r.flag(p.cppConstReference) && r.flag(p.cppByValueRecord) &&
           r.str(p.cppRetainedUntil) && r.flag(p.cppTransfer);
}

void pushNamespaceFunction(std::vector<std::uint8_t>& out, const NamespaceFunctionSymbol& fn)
{
    pushU8(out, static_cast<std::uint8_t>(fn.accessibility));
    pushU64(out, fn.projectOrdinal);
    pushU64(out, fn.sourceOrdinal);
    pushStr(out, fn.sourcePath);
    pushStr(out, fn.moduleName);
    pushStr(out, fn.namespaceName);
    pushStr(out, fn.name);
    pushStr(out, fn.declaredTypeKey);
    pushStr(out, fn.declaredErrorTypeKey);
    pushU8(out, static_cast<std::uint8_t>(fn.declaredOwnership));
    pushU32(out, static_cast<std::uint32_t>(fn.parameters.size()));
    for (const auto& p : fn.parameters)
    {
        pushMethodParameter(out, p);
    }
    pushStr(out, fn.signatureKey);
    pushStr(out, fn.callableIdentityKey);
    pushStr(out, fn.mangledName);
    pushStr(out, fn.cppCanonicalIdentity);
    pushOptStr(out, fn.cppClangUsr);
    pushStrVec(out, fn.cppAlternateNamespaces);
    pushStr(out, fn.cppCallingConvention);
    if (fn.cppReturnType)
    {
        pushU8(out, 1);
        pushCppType(out, *fn.cppReturnType);
    }
    else
    {
        pushU8(out, 0);
    }
    pushU32(out, static_cast<std::uint32_t>(fn.cppParameterTypes.size()));
    for (const auto& pt : fn.cppParameterTypes)
    {
        pushCppType(out, pt);
    }
    pushU8Vec(out, fn.cppObjectSizeModes);
    pushBool(out, fn.cppDllImport);
    pushStr(out, fn.cppDeclarationSpelling);
    pushSourcePoint(out, fn.cppLocation);
    pushBool(out, fn.cppTemplateSpecialization);
    pushStr(out, fn.cppMacroWrapper);
    pushBool(out, fn.isReferenceReturn);
    pushStr(out, fn.returnLifetimeName);
    pushStrVec(out, fn.lifetimeParameters);
    pushU32(out, static_cast<std::uint32_t>(fn.lifetimeOutlivesConstraints.size()));
    for (const auto& [a, b] : fn.lifetimeOutlivesConstraints)
    {
        pushStr(out, a);
        pushStr(out, b);
    }
    pushU32(out, static_cast<std::uint32_t>(fn.parameterEscapeSummary.size()));
    for (const auto e : fn.parameterEscapeSummary)
    {
        pushU8(out, static_cast<std::uint8_t>(e));
    }
    pushU32(out, fn.effects.bits());
    pushBool(out, fn.isVariadic);
    pushU8(out, static_cast<std::uint8_t>(fn.inliningPolicy));
    pushBool(out, fn.isExternC);
    pushBool(out, fn.isExportedC);
    pushBool(out, fn.isPrecompiled);
    pushBool(out, fn.isExtension);
    pushBool(out, fn.isStaticExtension);
    pushBool(out, fn.cppMemberTemplate);
    pushOptStr(out, fn.cppMemberTemplateOwnerUsr);
    pushU32(out, static_cast<std::uint32_t>(fn.operatorToken));
    pushStr(out, fn.cppDllRuntimeIdentity);
    pushOptBool(out, fn.cppMicrosoftVolatileSemantics);
    pushAbiPlan(out, fn.cppAbiPlan);
    pushBool(out, fn.cppDeleted);
    pushBool(out, fn.cppInaccessibleAssignment);
    pushStr(out, fn.cppOwnedRelease);
    pushBool(out, fn.cppFactoryConstruction);
    pushStr(out, fn.cppByValueDirectSymbol);
    pushBool(out, fn.cppByValueDirectDllImport);
    pushBool(out, fn.cppByValueDirect);
}

bool readNamespaceFunction(BinaryReader& r, NamespaceFunctionSymbol& fn)
{
    std::uint8_t acc = 0, own = 0, hasRet = 0, inl = 0;
    std::uint64_t projOrd = 0, srcOrd = 0;
    std::uint32_t pCount = 0, cppPCount = 0, ltCount = 0, escCount = 0, effBits = 0, opTok = 0;
    if (!r.u8(acc) || !r.u64(projOrd) || !r.u64(srcOrd) || !r.str(fn.sourcePath) || !r.str(fn.moduleName) ||
        !r.str(fn.namespaceName) || !r.str(fn.name) || !r.str(fn.declaredTypeKey) || !r.str(fn.declaredErrorTypeKey) ||
        !r.u8(own) || !r.u32(pCount) || pCount > r.rem())
    {
        return false;
    }
    fn.accessibility = static_cast<NamespaceFunctionAccessibility>(acc);
    fn.projectOrdinal = static_cast<std::size_t>(projOrd);
    fn.sourceOrdinal = static_cast<std::size_t>(srcOrd);
    fn.declaredOwnership = static_cast<sema::OwnershipKind>(own);
    fn.parameters.resize(pCount);
    for (std::uint32_t i = 0; i < pCount; ++i)
    {
        if (!readMethodParameter(r, fn.parameters[i]))
        {
            return false;
        }
    }
    if (!r.str(fn.signatureKey) || !r.str(fn.callableIdentityKey) || !r.str(fn.mangledName) ||
        !r.str(fn.cppCanonicalIdentity) || !r.optStr(fn.cppClangUsr) || !r.strVec(fn.cppAlternateNamespaces) ||
        !r.str(fn.cppCallingConvention) || !r.u8(hasRet))
    {
        return false;
    }
    if (hasRet)
    {
        interop::CppType rt;
        if (!readCppType(r, rt))
        {
            return false;
        }
        fn.cppReturnType = std::move(rt);
    }
    if (!r.u32(cppPCount) || cppPCount > r.rem())
    {
        return false;
    }
    fn.cppParameterTypes.resize(cppPCount);
    for (std::uint32_t i = 0; i < cppPCount; ++i)
    {
        if (!readCppType(r, fn.cppParameterTypes[i]))
        {
            return false;
        }
    }
    if (!r.u8Vec(fn.cppObjectSizeModes) || !r.flag(fn.cppDllImport) || !r.str(fn.cppDeclarationSpelling) ||
        !readSourcePoint(r, fn.cppLocation) || !r.flag(fn.cppTemplateSpecialization) || !r.str(fn.cppMacroWrapper) ||
        !r.flag(fn.isReferenceReturn) || !r.str(fn.returnLifetimeName) || !r.strVec(fn.lifetimeParameters) ||
        !r.u32(ltCount) || ltCount > r.rem())
    {
        return false;
    }
    fn.lifetimeOutlivesConstraints.resize(ltCount);
    for (std::uint32_t i = 0; i < ltCount; ++i)
    {
        if (!r.str(fn.lifetimeOutlivesConstraints[i].first) || !r.str(fn.lifetimeOutlivesConstraints[i].second))
        {
            return false;
        }
    }
    if (!r.u32(escCount) || escCount > r.rem())
    {
        return false;
    }
    fn.parameterEscapeSummary.resize(escCount);
    for (std::uint32_t i = 0; i < escCount; ++i)
    {
        std::uint8_t e = 0;
        if (!r.u8(e))
        {
            return false;
        }
        fn.parameterEscapeSummary[i] = static_cast<language::EscapeClass>(e);
    }
    if (!r.u32(effBits) || !r.flag(fn.isVariadic) || !r.u8(inl) || !r.flag(fn.isExternC) || !r.flag(fn.isExportedC) ||
        !r.flag(fn.isPrecompiled) || !r.flag(fn.isExtension) || !r.flag(fn.isStaticExtension) ||
        !r.flag(fn.cppMemberTemplate) || !r.optStr(fn.cppMemberTemplateOwnerUsr) || !r.u32(opTok) ||
        !r.str(fn.cppDllRuntimeIdentity) || !r.optBool(fn.cppMicrosoftVolatileSemantics) ||
        !readAbiPlan(r, fn.cppAbiPlan) || !r.flag(fn.cppDeleted) || !r.flag(fn.cppInaccessibleAssignment) ||
        !r.str(fn.cppOwnedRelease) || !r.flag(fn.cppFactoryConstruction) || !r.str(fn.cppByValueDirectSymbol) ||
        !r.flag(fn.cppByValueDirectDllImport) || !r.flag(fn.cppByValueDirect))
    {
        return false;
    }
    fn.effects = sema::EffectSet(static_cast<sema::Effect>(effBits));
    fn.inliningPolicy = static_cast<InliningPolicy>(inl);
    fn.operatorToken = static_cast<lexer::TokenKind>(opTok);
    return true;
}

std::vector<std::uint8_t> serializeFunctionBundle(const std::string& keyHex, const CppFunctionProjectionBundle& b)
{
    std::vector<std::uint8_t> body;
    body.reserve(1024 + b.functions.size() * 256 + b.deferredTemplates.size() * 256);
    pushU32(body, static_cast<std::uint32_t>(b.functions.size()));
    for (const auto& fn : b.functions)
    {
        pushNamespaceFunction(body, fn);
    }
    pushU32(body, static_cast<std::uint32_t>(b.deferredTemplates.size()));
    for (const auto& t : b.deferredTemplates)
    {
        pushStr(body, t.demandSignature);
        pushBool(body, t.directCall);
        pushU64(body, t.consumerProject);
        pushU64(body, t.declarationProject);
        pushU64(body, t.referenceIndex);
        pushStr(body, pathToUtf8(t.declarationProjectFile));
        pushCppFunctionDecl(body, t.declaration);
        pushStr(body, t.reason);
        pushU32(body, static_cast<std::uint32_t>(t.conflictingOrigins.size()));
        for (const auto& o : t.conflictingOrigins)
        {
            pushU64(body, o.declarationProject);
            pushU64(body, o.referenceIndex);
            pushStr(body, pathToUtf8(o.declarationProjectFile));
            pushCppFunctionDecl(body, o.declaration);
        }
    }
    const auto bodyHash = basic::sha256(body);
    std::vector<std::uint8_t> out;
    out.reserve(8 + 4 + 4 + keyHex.size() + 32 + body.size());
    out.insert(out.end(), std::begin(kFuncProjMagic), std::end(kFuncProjMagic));
    pushU32(out, kProjSchema);
    pushStr(out, keyHex);
    out.insert(out.end(), bodyHash.begin(), bodyHash.end());
    out.insert(out.end(), body.begin(), body.end());
    return out;
}

bool deserializeFunctionBundle(std::span<const std::uint8_t> data, std::string_view expectedKeyHex,
                               CppFunctionProjectionBundle& out)
{
    BinaryReader r(data.data(), data.size());
    std::uint8_t magic[8]{};
    std::uint32_t schema = 0;
    std::string storedKey;
    basic::Sha256Digest storedHash{};
    if (!r.bytes(magic, 8) || std::memcmp(magic, kFuncProjMagic, 8) != 0)
    {
        return false;
    }
    if (!r.u32(schema) || schema != kProjSchema)
    {
        return false;
    }
    if (!r.str(storedKey) || storedKey != expectedKeyHex)
    {
        return false;
    }
    if (!r.bytes(storedHash.data(), storedHash.size()))
    {
        return false;
    }
    const std::size_t bodyOffset = data.size() - r.rem();
    if (basic::sha256(data.subspan(bodyOffset)) != storedHash)
    {
        return false;
    }

    CppFunctionProjectionBundle b;
    std::uint32_t fnCount = 0, defCount = 0;
    if (!r.u32(fnCount) || fnCount > r.rem())
    {
        return false;
    }
    b.functions.resize(fnCount);
    for (std::uint32_t i = 0; i < fnCount; ++i)
    {
        if (!readNamespaceFunction(r, b.functions[i]))
        {
            return false;
        }
    }
    if (!r.u32(defCount) || defCount > r.rem())
    {
        return false;
    }
    b.deferredTemplates.resize(defCount);
    for (std::uint32_t i = 0; i < defCount; ++i)
    {
        auto& t = b.deferredTemplates[i];
        std::uint64_t cons = 0, declProj = 0, refIdx = 0;
        std::string declFile;
        std::uint32_t confCount = 0;
        if (!r.str(t.demandSignature) || !r.flag(t.directCall) || !r.u64(cons) || !r.u64(declProj) || !r.u64(refIdx) ||
            !r.str(declFile) || !readCppFunctionDecl(r, t.declaration) || !r.str(t.reason) || !r.u32(confCount) ||
            confCount > r.rem())
        {
            return false;
        }
        t.consumerProject = static_cast<std::size_t>(cons);
        t.declarationProject = static_cast<std::size_t>(declProj);
        t.referenceIndex = static_cast<std::size_t>(refIdx);
        t.declarationProjectFile = pathFromUtf8(declFile);
        t.conflictingOrigins.resize(confCount);
        for (std::uint32_t c = 0; c < confCount; ++c)
        {
            auto& o = t.conflictingOrigins[c];
            std::uint64_t oProj = 0, oRef = 0;
            std::string oFile;
            if (!r.u64(oProj) || !r.u64(oRef) || !r.str(oFile) || !readCppFunctionDecl(r, o.declaration))
            {
                return false;
            }
            o.declarationProject = static_cast<std::size_t>(oProj);
            o.referenceIndex = static_cast<std::size_t>(oRef);
            o.declarationProjectFile = pathFromUtf8(oFile);
        }
    }
    if (r.rem() != 0)
    {
        return false;
    }
    out = std::move(b);
    return true;
}

std::vector<std::uint8_t> serializeGlobalBundle(const std::string& keyHex, const CppGlobalProjectionBundle& b)
{
    std::vector<std::uint8_t> body;
    body.reserve(512 + b.globals.size() * 160);
    pushU32(body, static_cast<std::uint32_t>(b.globals.size()));
    for (const auto& g : b.globals)
    {
        pushU8(body, static_cast<std::uint8_t>(g.accessibility));
        pushU64(body, g.projectOrdinal);
        pushU64(body, g.sourceOrdinal);
        pushStr(body, g.sourcePath);
        pushStr(body, g.moduleName);
        pushStr(body, g.namespaceName);
        pushStr(body, g.name);
        pushStr(body, g.declaredTypeKey);
        pushStr(body, g.identityKey);
        pushStr(body, g.storageName);
        pushU8(body, static_cast<std::uint8_t>(g.initializerKind));
        pushU64(body, g.integerValue);
        pushDouble(body, g.floatingValue);
        pushBool(body, g.booleanValue);
        pushStr(body, g.stringValue);
        pushBool(body, g.hasArrayInitializer);
        pushU32(body, static_cast<std::uint32_t>(g.arrayIntegerValues.size()));
        for (const auto v : g.arrayIntegerValues)
        {
            pushU64(body, v);
        }
        pushU32(body, static_cast<std::uint32_t>(g.arrayFloatingValues.size()));
        for (const auto v : g.arrayFloatingValues)
        {
            pushDouble(body, v);
        }
        pushBool(body, g.isConst);
        pushBool(body, g.isPrecompiled);
        pushBool(body, g.isCppExternal);
        pushBool(body, g.isCppEnumConstant);
        pushBool(body, g.cppDllImport);
        pushBool(body, g.isVolatile);
        pushBool(body, g.isCppReadonly);
        pushBool(body, g.cppPointerPointeeReadonly);
        pushStr(body, g.cppImportError);
        pushBool(body, g.cppPointerPointeeVolatile);
        pushOptBool(body, g.cppMicrosoftVolatileSemantics);
        pushOptU64(body, g.cppStorageSizeBits);
        pushOptU64(body, g.cppDeclarationAlignmentBits);
        pushOptStr(body, g.cppClangUsr);
        pushBool(body, g.cppCGlobal);
        pushBool(body, g.cppCInternalLinkage);
        pushStr(body, g.cppCanonicalCType);
        pushStr(body, g.cppTlsRuntimeIdentity);
        pushOptStr(body, g.cppReconciledStateKey);
        pushBool(body, g.cppThreadLocal);
        pushBool(body, g.cppTlsOnDemand);
        pushBool(body, g.cppReferenceStorage);
        pushBool(body, g.cppAtomicStorage);
        pushBool(body, g.cppPointerPointeeAtomic);
        pushBool(body, g.cppMacroAccessor);
        pushBool(body, g.cppMacroValue);
        pushBool(body, g.cppFromPrecompiledCatalog);
        pushU8(body, g.cppPointerLevelQualifiers);
    }
    const auto bodyHash = basic::sha256(body);
    std::vector<std::uint8_t> out;
    out.reserve(8 + 4 + 4 + keyHex.size() + 32 + body.size());
    out.insert(out.end(), std::begin(kGlobProjMagic), std::end(kGlobProjMagic));
    pushU32(out, kProjSchema);
    pushStr(out, keyHex);
    out.insert(out.end(), bodyHash.begin(), bodyHash.end());
    out.insert(out.end(), body.begin(), body.end());
    return out;
}

bool deserializeGlobalBundle(std::span<const std::uint8_t> data, std::string_view expectedKeyHex,
                             CppGlobalProjectionBundle& out)
{
    BinaryReader r(data.data(), data.size());
    std::uint8_t magic[8]{};
    std::uint32_t schema = 0;
    std::string storedKey;
    basic::Sha256Digest storedHash{};
    if (!r.bytes(magic, 8) || std::memcmp(magic, kGlobProjMagic, 8) != 0)
    {
        return false;
    }
    if (!r.u32(schema) || schema != kProjSchema)
    {
        return false;
    }
    if (!r.str(storedKey) || storedKey != expectedKeyHex)
    {
        return false;
    }
    if (!r.bytes(storedHash.data(), storedHash.size()))
    {
        return false;
    }
    const std::size_t bodyOffset = data.size() - r.rem();
    if (basic::sha256(data.subspan(bodyOffset)) != storedHash)
    {
        return false;
    }

    CppGlobalProjectionBundle b;
    std::uint32_t count = 0;
    if (!r.u32(count) || count > r.rem())
    {
        return false;
    }
    b.globals.resize(count);
    for (std::uint32_t i = 0; i < count; ++i)
    {
        auto& g = b.globals[i];
        std::uint8_t acc = 0, initKind = 0;
        std::uint64_t projOrd = 0, srcOrd = 0;
        std::uint32_t arrIntCount = 0, arrFltCount = 0;
        if (!r.u8(acc) || !r.u64(projOrd) || !r.u64(srcOrd) || !r.str(g.sourcePath) || !r.str(g.moduleName) ||
            !r.str(g.namespaceName) || !r.str(g.name) || !r.str(g.declaredTypeKey) || !r.str(g.identityKey) ||
            !r.str(g.storageName) || !r.u8(initKind) || !r.u64(g.integerValue) || !r.f64(g.floatingValue) ||
            !r.flag(g.booleanValue) || !r.str(g.stringValue) || !r.flag(g.hasArrayInitializer) || !r.u32(arrIntCount) ||
            arrIntCount > r.rem() / 8 + 1)
        {
            return false;
        }
        g.accessibility = static_cast<NamespaceFunctionAccessibility>(acc);
        g.projectOrdinal = static_cast<std::size_t>(projOrd);
        g.sourceOrdinal = static_cast<std::size_t>(srcOrd);
        g.initializerKind = static_cast<NamespaceStateInitializerKind>(initKind);
        g.arrayIntegerValues.resize(arrIntCount);
        for (std::uint32_t k = 0; k < arrIntCount; ++k)
        {
            if (!r.u64(g.arrayIntegerValues[k]))
            {
                return false;
            }
        }
        if (!r.u32(arrFltCount) || arrFltCount > r.rem() / 8 + 1)
        {
            return false;
        }
        g.arrayFloatingValues.resize(arrFltCount);
        for (std::uint32_t k = 0; k < arrFltCount; ++k)
        {
            if (!r.f64(g.arrayFloatingValues[k]))
            {
                return false;
            }
        }
        if (!r.flag(g.isConst) || !r.flag(g.isPrecompiled) || !r.flag(g.isCppExternal) ||
            !r.flag(g.isCppEnumConstant) || !r.flag(g.cppDllImport) || !r.flag(g.isVolatile) ||
            !r.flag(g.isCppReadonly) || !r.flag(g.cppPointerPointeeReadonly) || !r.str(g.cppImportError) ||
            !r.flag(g.cppPointerPointeeVolatile) || !r.optBool(g.cppMicrosoftVolatileSemantics) ||
            !r.optU64(g.cppStorageSizeBits) || !r.optU64(g.cppDeclarationAlignmentBits) || !r.optStr(g.cppClangUsr) ||
            !r.flag(g.cppCGlobal) || !r.flag(g.cppCInternalLinkage) || !r.str(g.cppCanonicalCType) ||
            !r.str(g.cppTlsRuntimeIdentity) || !r.optStr(g.cppReconciledStateKey) || !r.flag(g.cppThreadLocal) ||
            !r.flag(g.cppTlsOnDemand) || !r.flag(g.cppReferenceStorage) || !r.flag(g.cppAtomicStorage) ||
            !r.flag(g.cppPointerPointeeAtomic) || !r.flag(g.cppMacroAccessor) || !r.flag(g.cppMacroValue) ||
            !r.flag(g.cppFromPrecompiledCatalog) || !r.u8(g.cppPointerLevelQualifiers))
        {
            return false;
        }
    }
    if (r.rem() != 0)
    {
        return false;
    }
    out = std::move(b);
    return true;
}

bool writeAtomicBinaryFile(const std::filesystem::path& path, std::span<const std::uint8_t> payload)
{
    std::error_code ec;
    std::filesystem::create_directories(path.parent_path(), ec);
    if (ec)
    {
        return false;
    }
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
        if (!stream)
        {
            return false;
        }
        stream.write(reinterpret_cast<const char*>(payload.data()), static_cast<std::streamsize>(payload.size()));
        stream.flush();
        if (!stream.good())
        {
            stream.close();
            std::filesystem::remove(tmpPath, ec);
            return false;
        }
    }
#ifdef _WIN32
    if (!MoveFileExW(tmpPath.c_str(), path.c_str(), MOVEFILE_REPLACE_EXISTING | MOVEFILE_WRITE_THROUGH))
    {
        std::filesystem::remove(tmpPath, ec);
        return false;
    }
#else
    std::filesystem::rename(tmpPath, path, ec);
    if (ec)
    {
        std::filesystem::remove(tmpPath, ec);
        return false;
    }
#endif
    return true;
}

bool projectionRamEnabled() noexcept
{
    static const bool enabled = []() -> bool
    {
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
            if (v == "0" || v == "false" || v == "off" || v == "OFF")
                return false;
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
    if (!stream)
    {
        return false;
    }
    const auto sz = stream.tellg();
    if (sz < 0)
    {
        return false;
    }
    out.resize(static_cast<std::size_t>(sz));
    stream.seekg(0, std::ios::beg);
    if (!out.empty() && !stream.read(reinterpret_cast<char*>(out.data()), sz))
    {
        out.clear();
        return false;
    }
    return true;
}

bool appendBaseProjectionKey(const compilation::ProjectGraph& graph,
                             std::span<const interop::CppProjectSessions> sessions, const ProjectNameLookup& nameLookup,
                             bool includeActiveSpecializations, std::vector<std::uint8_t>& bytes,
                             std::filesystem::path& cppInteropRoot)
{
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
            if (!session)
            {
                pushU8(bytes, 0);
                continue;
            }
            const auto id = session->cacheIdentity();
            if (!id || id->libraryDir.empty() || id->headersHash.empty())
            {
                return false; // Cache disabled or non-persistent session: bypass cleanly.
            }
            if (cppInteropRoot.empty() && id->libraryDir.has_parent_path())
            {
                cppInteropRoot = id->libraryDir.parent_path();
            }
            pushU8(bytes, 1);
            pushStr(bytes, id->compilerRelease);
            pushStr(bytes, id->clangVersion);
            pushStr(bytes, id->abi);
            pushStr(bytes, id->libraryKey);
            pushStr(bytes, id->optionsHash);
            pushStr(bytes, id->headersHash);
            if (includeActiveSpecializations)
            {
                pushStr(bytes, session->activeSpecializationDigest());
            }

            auto layouts = session->nativeStructLayoutsSnapshot();
            std::sort(layouts.begin(), layouts.end(),
                      [](const interop::CppNativeStructLayout& a, const interop::CppNativeStructLayout& b)
                      {
                          if (a.moduleName != b.moduleName)
                          {
                              return a.moduleName < b.moduleName;
                          }
                          if (a.namespaceSegments != b.namespaceSegments)
                          {
                              return a.namespaceSegments < b.namespaceSegments;
                          }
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
                for (const auto off : l.fieldOffsets)
                {
                    pushU64(bytes, off);
                }
                pushU32(bytes, static_cast<std::uint32_t>(l.methodSymbols.size()));
                for (const auto& [mName, pCount, mSym, fileId, offset] : l.methodSymbols)
                {
                    pushStr(bytes, mName);
                    pushU64(bytes, static_cast<std::uint64_t>(pCount));
                    pushStr(bytes, mSym);
                    pushU32(bytes, fileId);
                    pushU32(bytes, offset);
                }
            }
        }
    }
    if (cppInteropRoot.empty())
    {
        return false;
    }

    // 3. Exact C++ imported type table and named type identities visible to the providers.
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
        else
        {
            pushU8(bytes, 0);
        }
        if (t.memberAccessLayout)
        {
            pushU8(bytes, 1);
            pushU64(bytes, t.memberAccessLayout->sizeBytes);
            pushU64(bytes, t.memberAccessLayout->alignmentBytes);
        }
        else
        {
            pushU8(bytes, 0);
        }
        if (t.enumBase)
        {
            pushU8(bytes, 1);
            pushU32(bytes, static_cast<std::uint32_t>(t.enumBase->token));
            pushStr(bytes, t.enumBase->name);
        }
        else
        {
            pushU8(bytes, 0);
        }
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
    return true;
}

void appendPrecompiledCatalogsKey(std::span<const PrecompiledSyntaxModule> precompiledModules,
                                  std::vector<std::uint8_t>& bytes)
{
    std::uint32_t catalogCount = 0;
    for (const auto& mod : precompiledModules)
    {
        if (!mod.cppCTypeCatalog.empty())
        {
            ++catalogCount;
        }
    }
    pushU32(bytes, catalogCount);
    for (const auto& mod : precompiledModules)
    {
        if (mod.cppCTypeCatalog.empty())
        {
            continue;
        }
        pushStr(bytes, mod.moduleName);
        const auto h = basic::sha256(mod.cppCTypeCatalog);
        bytes.insert(bytes.end(), h.begin(), h.end());
    }
}

bool demandMatchesDeferredCandidate(const CppFunctionDemand& item, const interop::CppDeferredFunctionCandidate& cand)
{
    if (item.syntax != cand.syntax || item.projectOrdinal != cand.consumerProject ||
        item.directCall != cand.directCall ||
        std::find(item.visibleProjects.begin(), item.visibleProjects.end(), cand.declarationProject) ==
            item.visibleProjects.end())
    {
        return false;
    }
    if (!cand.declaration)
    {
        return false;
    }
    if (CppMemberProjectionCache::isCppOperatorDemandName(item.lookupName))
    {
        return cand.declaration->name == item.lookupName;
    }
    for (const auto& ns : item.lookupNamespaces)
    {
        std::string qualified;
        qualified.reserve(ns.size() + item.lookupName.size() + 4);
        for (const char c : ns)
        {
            if (c == '.')
            {
                qualified += "::";
            }
            else
            {
                qualified.push_back(c);
            }
        }
        if (!qualified.empty())
        {
            qualified += "::";
        }
        qualified += item.lookupName;
        if (qualified == cand.declaration->qualifiedName)
        {
            return true;
        }
    }
    return false;
}
} // namespace

bool CppMemberProjectionCache::isCppOperatorDemandName(std::string_view name) noexcept
{
    return name.size() > 8 && name.starts_with("operator") && !std::isalnum(static_cast<unsigned char>(name[8])) &&
           name[8] != '_';
}

std::string CppMemberProjectionCache::canonicalFunctionDemandSignature(const CppFunctionDemand& demand)
{
    std::string sig;
    if (demand.directCall)
    {
        sig.reserve(64 + demand.lookupName.size() + demand.lookupNamespaces.size() * 16);
        sig += "D|";
        sig += std::to_string(demand.projectOrdinal);
        sig.push_back('|');
        for (const auto p : demand.visibleProjects)
        {
            sig += std::to_string(p);
            sig.push_back(',');
        }
        sig.push_back('|');
        for (const auto& ns : demand.lookupNamespaces)
        {
            sig += ns;
            sig.push_back('\x1e');
        }
        sig.push_back('|');
        sig += demand.lookupName;
    }
    else if (isCppOperatorDemandName(demand.lookupName))
    {
        sig.reserve(32 + demand.lookupName.size());
        sig += "O|";
        sig += std::to_string(demand.projectOrdinal);
        sig.push_back('|');
        for (const auto p : demand.visibleProjects)
        {
            sig += std::to_string(p);
            sig.push_back(',');
        }
        sig.push_back('|');
        sig += demand.lookupName;
    }
    else
    {
        sig.reserve(64 + demand.lookupName.size() + demand.lookupNamespaces.size() * 16);
        sig += "N|";
        sig += std::to_string(demand.projectOrdinal);
        sig.push_back('|');
        for (const auto p : demand.visibleProjects)
        {
            sig += std::to_string(p);
            sig.push_back(',');
        }
        sig.push_back('|');
        for (const auto& ns : demand.lookupNamespaces)
        {
            sig += ns;
            sig.push_back('\x1e');
        }
        sig.push_back('|');
        sig += demand.lookupName;
    }
    return sig;
}

std::string CppMemberProjectionCache::canonicalGlobalDemandSignature(const CppFunctionDemand& demand)
{
    std::string sig;
    sig.reserve(48 + demand.lookupName.size() + demand.lookupNamespaces.size() * 16);
    for (const auto p : demand.visibleProjects)
    {
        sig += std::to_string(p);
        sig.push_back(',');
    }
    sig.push_back('|');
    for (const auto& ns : demand.lookupNamespaces)
    {
        sig += ns;
        sig.push_back('\x1e');
    }
    sig.push_back('|');
    sig += demand.lookupName;
    return sig;
}

std::unordered_map<std::string, std::string>
CppMemberProjectionCache::computeImportedTypeDigests(const ProjectNameLookup& nameLookup)
{
    std::unordered_map<std::string, std::string> map;
    const auto importedTypes = nameLookup.cppImportedTypes();
    map.reserve(importedTypes.size() * 2 + 16);
    std::vector<std::uint8_t> scratch;
    scratch.reserve(512);
    for (const auto& t : importedTypes)
    {
        scratch.clear();
        pushImportedTypeDescriptor(scratch, t);
        map.insert_or_assign(t.identity.key(), basic::sha256Hex(basic::sha256(scratch)));
    }
    return map;
}

std::optional<CppLibraryMemberProjectionKey>
CppMemberProjectionCache::computeLibraryKey(const compilation::ProjectGraph& graph, std::size_t projectOrdinal,
                                            std::size_t referenceIndex, const interop::CppInteropSession& session,
                                            std::uint8_t activeProviderMask)
{
    if (activeProviderMask == 0)
    {
        return std::nullopt;
    }
    const auto id = session.cacheIdentity();
    if (!id || id->libraryDir.empty() || id->headersHash.empty())
    {
        return std::nullopt;
    }

    std::vector<std::uint8_t> bytes;
    bytes.reserve(2048);
    pushStr(bytes, "NativeSharp.CppLibraryMemberProjectionKey.v1");
    pushStr(bytes, kCompilerReleaseVersion);
    pushU8(bytes, activeProviderMask);
    pushU64(bytes, projectOrdinal);
    pushU64(bytes, referenceIndex);

    pushU32(bytes, static_cast<std::uint32_t>(graph.projects().size()));
    for (const auto& project : graph.projects())
    {
        pushStr(bytes, pathToUtf8(project.projectFile()));
        pushStr(bytes, project.moduleName());
    }

    pushStr(bytes, id->compilerRelease);
    pushStr(bytes, id->clangVersion);
    pushStr(bytes, id->abi);
    pushStr(bytes, id->libraryKey);
    pushStr(bytes, id->optionsHash);
    pushStr(bytes, id->headersHash);
    pushStr(bytes, session.activeSpecializationDigest());

    auto layouts = session.nativeStructLayoutsSnapshot();
    std::sort(layouts.begin(), layouts.end(),
              [](const interop::CppNativeStructLayout& a, const interop::CppNativeStructLayout& b)
              {
                  if (a.moduleName != b.moduleName)
                  {
                      return a.moduleName < b.moduleName;
                  }
                  if (a.namespaceSegments != b.namespaceSegments)
                  {
                      return a.namespaceSegments < b.namespaceSegments;
                  }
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
        for (const auto off : l.fieldOffsets)
        {
            pushU64(bytes, off);
        }
        pushU32(bytes, static_cast<std::uint32_t>(l.methodSymbols.size()));
        for (const auto& [mName, pCount, mSym, fileId, offset] : l.methodSymbols)
        {
            pushStr(bytes, mName);
            pushU64(bytes, static_cast<std::uint64_t>(pCount));
            pushStr(bytes, mSym);
            pushU32(bytes, fileId);
            pushU32(bytes, offset);
        }
    }

    return CppLibraryMemberProjectionKey{id->libraryDir, basic::sha256Hex(basic::sha256(bytes))};
}

bool CppMemberProjectionCache::lookupLibrary(const CppLibraryMemberProjectionKey& key,
                                             const std::unordered_map<std::string, std::string>& importedTypeDigests,
                                             CppLibraryMemberProjectionEntry& out)
{
    CppLibraryMemberProjectionEntry candidate;
    bool loaded = false;
    bool fromRam = false;
    if (projectionRamEnabled() && ProjectionRamStore::instance().findLibrary(key.digestHex, candidate))
    {
        loaded = true;
        fromRam = true;
    }
    else
    {
        const auto path = libraryProjectionFilePath(key);
        std::error_code ec;
        if (!std::filesystem::is_regular_file(path, ec) || ec)
        {
            return false;
        }
        std::vector<std::uint8_t> bytes;
        if (!readBinaryFile(path, bytes) || !deserializeLibraryEntry(bytes, key.digestHex, candidate))
        {
            basic::PhaseCounters::add("cpp.member-projection.fallback");
            return false;
        }
        loaded = true;
    }
    if (!loaded)
    {
        return false;
    }

    // Validate every owned and cross-library referenced C++ type still has the exact same semantic digest.
    for (const auto& [typeKey, expectedDigest] : candidate.referencedTypeDigests)
    {
        const auto it = importedTypeDigests.find(typeKey);
        if (it == importedTypeDigests.end() || it->second != expectedDigest)
        {
            return false;
        }
    }

    if (!fromRam && projectionRamEnabled())
    {
        ProjectionRamStore::instance().putLibrary(key.digestHex, candidate);
    }
    out = std::move(candidate);
    return true;
}

void CppMemberProjectionCache::storeLibrary(const CppLibraryMemberProjectionKey& key,
                                            const CppLibraryMemberProjectionEntry& entry)
{
    const auto path = libraryProjectionFilePath(key);
    const auto payload = serializeLibraryEntry(key.digestHex, entry);
    if (!writeAtomicBinaryFile(path, payload))
    {
        return;
    }
    if (projectionRamEnabled())
    {
        ProjectionRamStore::instance().putLibrary(key.digestHex, entry);
    }
    basic::PhaseCounters::add("cpp.member-projection.library-store");
}

std::vector<std::pair<std::string, std::string>> CppMemberProjectionCache::collectReferencedTypeDigests(
    const CppMemberProjectionBundle& bundle, std::span<const std::string> ownedTypeKeys,
    const std::unordered_map<std::string, std::string>& importedTypeDigests)
{
    std::set<std::string> refs;
    for (const auto& k : ownedTypeKeys)
    {
        refs.insert(k);
    }
    for (const auto& m : bundle.lifetimeMethods)
    {
        refs.insert(m.ownerIdentityKey);
        for (const auto& p : m.parameterTypeKeys)
        {
            collectTypeKeyReferences(p, refs);
        }
    }
    for (const auto& m : bundle.instanceMethods)
    {
        refs.insert(m.ownerIdentityKey);
        collectTypeKeyReferences(m.returnTypeKey, refs);
        for (const auto& p : m.parameterTypeKeys)
        {
            collectTypeKeyReferences(p, refs);
        }
    }
    for (const auto& f : bundle.instanceFields)
    {
        refs.insert(f.ownerIdentityKey);
        collectTypeKeyReferences(f.typeKey, refs);
    }
    for (const auto& m : bundle.staticMethods)
    {
        refs.insert(m.ownerIdentityKey);
        collectTypeKeyReferences(m.returnTypeKey, refs);
        for (const auto& p : m.parameterTypeKeys)
        {
            collectTypeKeyReferences(p, refs);
        }
    }
    for (const auto& f : bundle.staticFields)
    {
        refs.insert(f.ownerIdentityKey);
        collectTypeKeyReferences(f.typeKey, refs);
    }
    std::vector<std::pair<std::string, std::string>> result;
    result.reserve(refs.size());
    for (const auto& k : refs)
    {
        if (const auto it = importedTypeDigests.find(k); it != importedTypeDigests.end())
        {
            result.emplace_back(k, it->second);
        }
    }
    return result;
}

std::optional<CppMemberProjectionCacheKey>
CppMemberProjectionCache::computeKey(const compilation::ProjectGraph& graph,
                                     std::span<const interop::CppProjectSessions> sessions,
                                     const ProjectNameLookup& nameLookup, std::uint8_t activeProviderMask)
{
    if (sessions.empty() || activeProviderMask == 0)
    {
        return std::nullopt;
    }

    std::filesystem::path cppInteropRoot;
    std::vector<std::uint8_t> bytes;
    bytes.reserve(4096);
    pushStr(bytes, "NativeSharp.CppMemberProjectionKey.v1");
    pushStr(bytes, kCompilerReleaseVersion);
    pushU8(bytes, activeProviderMask);
    if (!appendBaseProjectionKey(graph, sessions, nameLookup, true, bytes, cppInteropRoot))
    {
        return std::nullopt;
    }

    return CppMemberProjectionCacheKey{cppInteropRoot / "_projections", basic::sha256Hex(basic::sha256(bytes))};
}

bool CppMemberProjectionCache::lookup(const CppMemberProjectionCacheKey& key, CppMemberProjectionBundle& out)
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
    {
        ProjectionRamStore::instance().put(key.digestHex, out);
    }
    basic::PhaseCounters::add("cpp.member-projection.disk-hit");
    return true;
}

void CppMemberProjectionCache::store(const CppMemberProjectionCacheKey& key, const CppMemberProjectionBundle& bundle)
{
    const auto path = projectionFilePath(key);
    const auto payload = serializeBundle(key.digestHex, bundle);
    if (!writeAtomicBinaryFile(path, payload))
    {
        return;
    }

    if (projectionRamEnabled())
    {
        ProjectionRamStore::instance().put(key.digestHex, bundle);
    }
    basic::PhaseCounters::add("cpp.member-projection.store");
}

std::optional<CppMemberProjectionCacheKey> CppMemberProjectionCache::computeFunctionsKey(
    const compilation::ProjectGraph& graph, std::span<const interop::CppProjectSessions> sessions,
    const ProjectNameLookup& nameLookup, std::span<const PrecompiledSyntaxModule> precompiledModules,
    std::span<const CppFunctionDemand> demands)
{
    if (sessions.empty())
    {
        return std::nullopt;
    }
    std::filesystem::path cppInteropRoot;
    std::vector<std::uint8_t> bytes;
    bytes.reserve(8192);
    pushStr(bytes, "NativeSharp.CppFunctionProjectionKey.v1");
    pushStr(bytes, kCompilerReleaseVersion);
    if (!appendBaseProjectionKey(graph, sessions, nameLookup, true, bytes, cppInteropRoot))
    {
        return std::nullopt;
    }
    appendPrecompiledCatalogsKey(precompiledModules, bytes);

    std::vector<std::string> uniqueSigs;
    uniqueSigs.reserve(demands.size());
    for (const auto& d : demands)
    {
        if (d.lookupName.empty())
        {
            continue;
        }
        uniqueSigs.push_back(canonicalFunctionDemandSignature(d));
    }
    std::sort(uniqueSigs.begin(), uniqueSigs.end());
    uniqueSigs.erase(std::unique(uniqueSigs.begin(), uniqueSigs.end()), uniqueSigs.end());
    pushStrVec(bytes, uniqueSigs);

    return CppMemberProjectionCacheKey{cppInteropRoot / "_projections", basic::sha256Hex(basic::sha256(bytes))};
}

bool CppMemberProjectionCache::lookupFunctions(const CppMemberProjectionCacheKey& key,
                                               std::span<const CppFunctionDemand> demands,
                                               std::vector<NamespaceFunctionSymbol>& outFunctions,
                                               std::vector<interop::CppDeferredFunctionCandidate>& outDeferred)
{
    CppFunctionProjectionBundle bundle;
    bool hit = false;
    if (projectionRamEnabled() && ProjectionRamStore::instance().findFunctions(key.digestHex, bundle))
    {
        basic::PhaseCounters::add("cpp.function-projection.ram-hit");
        hit = true;
    }
    else
    {
        const auto path = functionsProjectionFilePath(key);
        std::error_code ec;
        if (!std::filesystem::is_regular_file(path, ec) || ec)
        {
            basic::PhaseCounters::add("cpp.function-projection.miss");
            return false;
        }
        std::vector<std::uint8_t> bytes;
        if (!readBinaryFile(path, bytes) || !deserializeFunctionBundle(bytes, key.digestHex, bundle))
        {
            basic::PhaseCounters::add("cpp.function-projection.fallback");
            basic::PhaseCounters::add("cpp.function-projection.miss");
            return false;
        }
        if (projectionRamEnabled())
        {
            ProjectionRamStore::instance().putFunctions(key.digestHex, bundle);
        }
        basic::PhaseCounters::add("cpp.function-projection.disk-hit");
        hit = true;
    }
    if (!hit)
    {
        return false;
    }

    outFunctions = std::move(bundle.functions);
    outDeferred.clear();
    if (!bundle.deferredTemplates.empty())
    {
        struct SharedTemplate
        {
            const CppDeferredCandidateTemplate* tmpl = nullptr;
            std::shared_ptr<const interop::CppFunctionDeclaration> sharedDecl;
        };

        std::unordered_map<std::string_view, std::vector<SharedTemplate>> bySig;
        bySig.reserve(bundle.deferredTemplates.size() * 2 + 8);
        for (const auto& t : bundle.deferredTemplates)
        {
            auto sharedDecl = std::make_shared<const interop::CppFunctionDeclaration>(t.declaration);
            bySig[t.demandSignature].push_back(SharedTemplate{&t, std::move(sharedDecl)});
        }
        std::unordered_set<std::string> emittedNonDirectSigs;
        for (const auto& d : demands)
        {
            if (d.lookupName.empty() || !d.syntax)
            {
                continue;
            }
            const std::string sig = canonicalFunctionDemandSignature(d);
            if (!d.directCall && !emittedNonDirectSigs.insert(sig).second)
            {
                continue;
            }
            const auto it = bySig.find(sig);
            if (it == bySig.end())
            {
                continue;
            }
            for (const auto& entry : it->second)
            {
                const auto& t = *entry.tmpl;
                outDeferred.push_back(interop::CppDeferredFunctionCandidate{
                    d.syntax, t.directCall, t.consumerProject, t.declarationProject, t.referenceIndex,
                    t.declarationProjectFile, entry.sharedDecl, t.reason, t.conflictingOrigins});
            }
        }
    }
    return true;
}

void CppMemberProjectionCache::storeFunctions(const CppMemberProjectionCacheKey& key,
                                              std::span<const CppFunctionDemand> demands,
                                              std::span<const NamespaceFunctionSymbol> functions,
                                              std::span<const interop::CppDeferredFunctionCandidate> deferred)
{
    CppFunctionProjectionBundle bundle;
    bundle.functions.assign(functions.begin(), functions.end());

    if (!deferred.empty())
    {
        std::unordered_multimap<const ast::AstNode*, const CppFunctionDemand*> demandsBySyntax;
        demandsBySyntax.reserve(demands.size() * 2 + 16);
        for (const auto& d : demands)
        {
            if (d.syntax && !d.lookupName.empty())
            {
                demandsBySyntax.emplace(d.syntax, &d);
            }
        }

        std::set<std::tuple<std::string, std::size_t, std::size_t, std::string, std::string, std::string>>
            seenTemplates;
        bundle.deferredTemplates.reserve(deferred.size());
        for (const auto& cand : deferred)
        {
            if (!cand.declaration || !cand.syntax)
            {
                return;
            }
            const CppFunctionDemand* matchedDemand = nullptr;
            const auto range = demandsBySyntax.equal_range(cand.syntax);
            for (auto it = range.first; it != range.second; ++it)
            {
                if (demandMatchesDeferredCandidate(*it->second, cand))
                {
                    matchedDemand = it->second;
                    break;
                }
            }
            if (!matchedDemand)
            {
                return; // Safety fallback: do not persist unmapped deferred candidate.
            }
            const std::string sig = canonicalFunctionDemandSignature(*matchedDemand);
            auto dedupKey =
                std::make_tuple(sig, cand.declarationProject, cand.referenceIndex, cand.declaration->qualifiedName,
                                cand.declaration->canonicalFunctionType, cand.reason);
            if (!seenTemplates.insert(std::move(dedupKey)).second)
            {
                continue;
            }
            bundle.deferredTemplates.push_back(CppDeferredCandidateTemplate{
                sig, cand.directCall, cand.consumerProject, cand.declarationProject, cand.referenceIndex,
                cand.declarationProjectFile, *cand.declaration, cand.reason, cand.conflictingOrigins});
        }
    }

    const auto path = functionsProjectionFilePath(key);
    const auto payload = serializeFunctionBundle(key.digestHex, bundle);
    if (!writeAtomicBinaryFile(path, payload))
    {
        return;
    }

    if (projectionRamEnabled())
    {
        ProjectionRamStore::instance().putFunctions(key.digestHex, std::move(bundle));
    }
    basic::PhaseCounters::add("cpp.function-projection.store");
}

std::optional<CppMemberProjectionCacheKey> CppMemberProjectionCache::computeGlobalsKey(
    const compilation::ProjectGraph& graph, std::span<const interop::CppProjectSessions> sessions,
    const ProjectNameLookup& nameLookup, std::span<const PrecompiledSyntaxModule> precompiledModules,
    std::span<const CppFunctionDemand> demands)
{
    if (sessions.empty())
    {
        return std::nullopt;
    }
    std::filesystem::path cppInteropRoot;
    std::vector<std::uint8_t> bytes;
    bytes.reserve(8192);
    pushStr(bytes, "NativeSharp.CppGlobalProjectionKey.v1");
    pushStr(bytes, kCompilerReleaseVersion);
    // Globals/enumerators/object-macros do not depend on function-template specializations,
    // so excluding activeSpecializationDigest lets Round 1 and Round 2 share the exact same key.
    if (!appendBaseProjectionKey(graph, sessions, nameLookup, false, bytes, cppInteropRoot))
    {
        return std::nullopt;
    }
    appendPrecompiledCatalogsKey(precompiledModules, bytes);

    std::vector<std::string> uniqueSigs;
    uniqueSigs.reserve(demands.size());
    for (const auto& d : demands)
    {
        if (d.lookupName.empty())
        {
            continue;
        }
        uniqueSigs.push_back(canonicalGlobalDemandSignature(d));
    }
    std::sort(uniqueSigs.begin(), uniqueSigs.end());
    uniqueSigs.erase(std::unique(uniqueSigs.begin(), uniqueSigs.end()), uniqueSigs.end());
    pushStrVec(bytes, uniqueSigs);

    return CppMemberProjectionCacheKey{cppInteropRoot / "_projections", basic::sha256Hex(basic::sha256(bytes))};
}

bool CppMemberProjectionCache::lookupGlobals(const CppMemberProjectionCacheKey& key,
                                             std::vector<NamespaceStateSymbol>& outGlobals)
{
    CppGlobalProjectionBundle bundle;
    if (projectionRamEnabled() && ProjectionRamStore::instance().findGlobals(key.digestHex, bundle))
    {
        outGlobals = std::move(bundle.globals);
        basic::PhaseCounters::add("cpp.global-projection.ram-hit");
        return true;
    }
    const auto path = globalsProjectionFilePath(key);
    std::error_code ec;
    if (!std::filesystem::is_regular_file(path, ec) || ec)
    {
        basic::PhaseCounters::add("cpp.global-projection.miss");
        return false;
    }
    std::vector<std::uint8_t> bytes;
    if (!readBinaryFile(path, bytes) || !deserializeGlobalBundle(bytes, key.digestHex, bundle))
    {
        basic::PhaseCounters::add("cpp.global-projection.fallback");
        basic::PhaseCounters::add("cpp.global-projection.miss");
        return false;
    }
    if (projectionRamEnabled())
    {
        ProjectionRamStore::instance().putGlobals(key.digestHex, bundle);
    }
    outGlobals = std::move(bundle.globals);
    basic::PhaseCounters::add("cpp.global-projection.disk-hit");
    return true;
}

void CppMemberProjectionCache::storeGlobals(const CppMemberProjectionCacheKey& key,
                                            std::span<const NamespaceStateSymbol> globals)
{
    CppGlobalProjectionBundle bundle;
    bundle.globals.assign(globals.begin(), globals.end());
    const auto path = globalsProjectionFilePath(key);
    const auto payload = serializeGlobalBundle(key.digestHex, bundle);
    if (!writeAtomicBinaryFile(path, payload))
    {
        return;
    }

    if (projectionRamEnabled())
    {
        ProjectionRamStore::instance().putGlobals(key.digestHex, std::move(bundle));
    }
    basic::PhaseCounters::add("cpp.global-projection.store");
}
} // namespace nativesharp::frontend
