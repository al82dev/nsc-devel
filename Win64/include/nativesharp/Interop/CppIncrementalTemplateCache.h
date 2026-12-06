#pragma once

#include "nativesharp/Basic/Sha256.h"
#include "nativesharp/Basic/TransparentStringHash.h"
#include "nativesharp/Interop/CppInteropSession.h"

#include <cstdint>
#include <filesystem>
#include <functional>
#include <optional>
#include <span>
#include <string>
#include <string_view>
#include <unordered_map>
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

    // Optional<pair<bits, isSigned>> cached for evaluateIntegerConstantExpression (nullopt = not cached;
    // pair with hasValue=false means Clang rejected it).
    std::optional<std::optional<std::pair<std::uint64_t, bool>>> findIntegerConstExpr(std::string_view expr) const;
    void recordIntegerConstExpr(std::string expr, std::optional<std::pair<std::uint64_t, bool>> value);

    // AB0 S11 (T073): evaluateObjectMacroConstant results by macro name (outer nullopt = not cached; inner
    // nullopt = Clang said it is not a constant).
    std::optional<std::optional<CppGlobalDeclaration>> findObjectMacroConstant(std::string_view name) const;
    void recordObjectMacroConstant(std::string name, std::optional<CppGlobalDeclaration> value);

private:
    basic::Sha256Digest configHash_{};
    bool dirty_ = false;
    InstantiationMap instantiations_;
    IntegerConstExprMap intConstExprs_;
    ObjectMacroConstantMap macroConstants_;
};
}
