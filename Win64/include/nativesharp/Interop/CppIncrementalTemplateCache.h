#pragma once

#include "nativesharp/Basic/Sha256.h"
#include "nativesharp/Basic/TransparentStringHash.h"
#include "nativesharp/Interop/CppHeaderIndexWriter.h"
#include "nativesharp/Interop/CppInteropSession.h"

#include <cstdint>
#include <filesystem>
#include <functional>
#include <map>
#include <optional>
#include <set>
#include <span>
#include <string>
#include <string_view>
#include <tuple>
#include <unordered_map>
#include <unordered_set>
#include <utility>

namespace nativesharp::interop
{
// T15-04: Per-project incremental store (<project>/obj/nativesharp/cpp-cache/<key>.nscppinc)
// persisting deduced C++ template instantiations, macro call signatures, and integer constant
// expression evaluations. Automatically invalidated when the base .nscppidx configHash changes.
class CppIncrementalTemplateCache
{
public:
    using InstantiationMap = std::unordered_map<std::string, CppTemplateInstantiation,
                                                basic::TransparentStringHash, std::equal_to<>>;
    using IntegerConstExprMap = std::unordered_map<std::string, std::optional<std::pair<std::uint64_t, bool>>,
                                                   basic::TransparentStringHash, std::equal_to<>>;
    // AB0 S11 (T073): object-like macro name -> the constant Clang evaluated (nullopt: not a constant).
    using ObjectMacroConstantMap = std::unordered_map<std::string, std::optional<CppGlobalDeclaration>,
                                                      basic::TransparentStringHash, std::equal_to<>>;
    // Semantic delta produced by a positive template instantiation or function/macro deduction.
    struct InstantiationDelta
    {
        std::vector<CppRecordDeclaration> records;
        std::vector<CppHeaderIndexRecordExtra> recordExtras;
        std::vector<CppFunctionDeclaration> freeFunctions;
        std::vector<CppTypeAliasDeclaration> typeAliases;
        std::vector<CppNativeStructLayout> nativeStructLayouts;
        std::vector<std::pair<std::string, CppRecordSpecialization>> recordSpecializations;
    };
    using InstantiationDeltaMap = std::unordered_map<std::string, InstantiationDelta,
                                                     basic::TransparentStringHash, std::equal_to<>>;
    using RecordSpecializationMap = std::unordered_map<std::string, std::optional<CppRecordSpecialization>,
                                                       basic::TransparentStringHash, std::equal_to<>>;

    CppIncrementalTemplateCache() = default;

    void reset(const basic::Sha256Digest& configHash);

    bool load(const std::filesystem::path& path,
              const basic::Sha256Digest& expectedConfigHash,
              std::string& error);

    bool saveAtomic(const std::filesystem::path& path, std::string& error) const;

    // AB0 S9 (T052): loads a .nscppinc for reading only (nsc --dump-cpp-index), taking the configuration hash
    // from the file itself instead of checking it, and returns that hash. Never used to decide a reuse.
    bool loadForInspection(const std::filesystem::path& path, basic::Sha256Digest& fileConfigHash,
                           std::string& error);

    // AB0 S9 (T052): read-only views of what the cache holds.
    const InstantiationMap& instantiations() const noexcept { return instantiations_; }
    const IntegerConstExprMap& integerConstExprs() const noexcept { return intConstExprs_; }
    const ObjectMacroConstantMap& objectMacroConstants() const noexcept { return macroConstants_; }
    const InstantiationDeltaMap& instantiationDeltas() const noexcept { return deltas_; }
    const RecordSpecializationMap& recordSpecializations() const noexcept { return recordSpecializations_; }

    bool isDirty() const noexcept { return dirty_; }
    void markClean() noexcept { dirty_ = false; }

    // Canonical request key builders for templates and function-like macros.
    static std::string makeTemplateKey(std::string_view kindTag,
                                       std::string_view name,
                                       bool isFunction,
                                       std::span<const CppTemplateArgument> arguments,
                                       std::span<const CppTemplateArgument> explicitArguments = {},
                                       const CppMacroCallSite* site = nullptr);

    std::optional<CppTemplateInstantiation> findInstantiation(std::string_view key) const;
    void recordInstantiation(std::string key, CppTemplateInstantiation value);

    bool isInstantiationAbsent(std::string_view key) const;
    void recordInstantiationAbsent(std::string key);

    const InstantiationDelta* findInstantiationDelta(std::string_view key) const;
    void recordInstantiationDelta(std::string key, InstantiationDelta delta);

    std::optional<std::optional<CppRecordSpecialization>> findRecordSpecialization(std::string_view usr) const;
    void recordRecordSpecialization(std::string usr, std::optional<CppRecordSpecialization> value);

    // Optional<pair<bits, isSigned>> cached for evaluateIntegerConstantExpression (nullopt = not cached;
    // pair with hasValue=false means Clang rejected it).
    std::optional<std::optional<std::pair<std::uint64_t, bool>>> findIntegerConstExpr(std::string_view expr) const;
    void recordIntegerConstExpr(std::string expr, std::optional<std::pair<std::uint64_t, bool>> value);

    // AB0 S11 (T073): evaluateObjectMacroConstant results by macro name (outer nullopt = not cached; inner
    // nullopt = Clang said it is not a constant).
    std::optional<std::optional<CppGlobalDeclaration>> findObjectMacroConstant(std::string_view name) const;
    void recordObjectMacroConstant(std::string name, std::optional<CppGlobalDeclaration> value);

private:
    // Built only when a key receives a second delta. Owned keys survive vector
    // reallocations and cache copies. The serialized representation stays ordered.
    struct DeltaIndex
    {
        explicit DeltaIndex(const InstantiationDelta& delta);
        void addRecord(const CppRecordDeclaration& record);
        bool containsRecord(const CppRecordDeclaration& record) const;

        std::unordered_set<std::string> recordUsrs;
        std::unordered_set<std::string> recordNames;
        std::unordered_set<std::string> namesWithoutUsr;
        std::set<std::tuple<std::string, std::string, std::optional<std::string>, std::string>> functions;
        std::unordered_set<std::string> aliases;
        std::map<std::tuple<std::string, std::vector<std::string>, std::string>, std::size_t> layouts;
        std::unordered_set<std::string> specializations;
    };
    std::unordered_map<std::string, DeltaIndex> deltaIndexes_;
    basic::Sha256Digest configHash_{};
    bool dirty_ = false;
    InstantiationMap instantiations_;
    std::unordered_set<std::string, basic::TransparentStringHash, std::equal_to<>> absentInstantiations_;
    IntegerConstExprMap intConstExprs_;
    ObjectMacroConstantMap macroConstants_;
    InstantiationDeltaMap deltas_;
    RecordSpecializationMap recordSpecializations_;
};
}
