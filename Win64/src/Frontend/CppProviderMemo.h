#pragma once

// EN: AB0 S3a. A memo of the C/C++ function and global providers between the deduction rounds of one
//     ProjectCompilation. Each round rebuilds the namespace function model and calls both providers again with
//     the demands of the bodies; while the demands and the sessions they see are the same, the answer is the same.
//
//     Identity (gate 11). Each demand contributes a CppProviderMemoDemandKey: the project, the demand syntax, the
//     qualified name it looks up (written name, lookup name and the namespaces it is looked up in), the visible
//     namespaces (lexical, imported, aliases) and projects, whether its call was already deduced, and the
//     generation of every session of each visible project (T04: the generation changes when Clang instantiates a
//     deduced specialization or a macro wrapper replaces the translation unit). A provider call is keyed by the
//     ordered list of its demand keys, so a hit gives exactly the output of the call that stored it, in the same
//     order (gate 13: never a partial entry; the providers deduplicate across demands, so the memo does not
//     split one call into per-demand pieces).
//
//     What the key does not hold, and why it may not: the name lookup (const between rounds; the only write,
//     setCppNativeMirrorTypes, sets the same map again) and the syntax units (parsed once). Both are inferences
//     recorded in AB0-results.md (T080).
// ES: AB0 S3a. Memo de los providers C/C++ de funciones y globales entre las rondas de deduccion de una
//     ProjectCompilation. Mientras las demandas y las sesiones que ven sean las mismas, la respuesta es la misma.

#include "nativesharp/Frontend/NamespaceFunctionSymbol.h"
#include "nativesharp/Frontend/NamespaceStateSymbol.h"
#include "nativesharp/Interop/CppDeferredFunctionCandidate.h"

#include <cstddef>
#include <cstdint>
#include <optional>
#include <span>
#include <string>
#include <utility>
#include <vector>

namespace nativesharp::ast
{
class AstNode;
}

namespace nativesharp::frontend
{
struct CppFunctionDemand;

// One demand's part of a provider call key.
struct CppProviderMemoDemandKey
{
    std::size_t projectOrdinal = 0;
    std::uint32_t fileId = 0;
    const ast::AstNode* syntax = nullptr;
    // The demand syntax as written and the qualified name it looks up.
    std::string writtenName;
    std::string lookupName;
    std::vector<std::string> lookupNamespaces;
    // Visible namespaces and projects.
    std::string lexicalNamespace;
    std::vector<std::string> importedNamespaces;
    std::vector<std::pair<std::string, std::string>> aliases; // sorted by alias
    std::vector<std::size_t> visibleProjects;
    bool directCall = false;
    // Deduced arguments: whether this call was already deduced; the deduced specializations themselves live in
    // the sessions, whose generations follow.
    bool deduced = false;
    // (session identity, generation) of every session of every visible project, in project then reference order.
    std::vector<std::pair<const void*, std::uint64_t>> sessionGenerations;

    // Appends an unambiguous encoding (length-prefixed fields) to `out`.
    void appendTo(std::string& out) const;
};

class CppProviderMemo
{
public:
    // The key of one provider call: its demand keys, in order.
    static std::string callKey(std::span<const CppProviderMemoDemandKey> demands);

    struct FunctionResult
    {
        std::vector<NamespaceFunctionSymbol> functions;
        std::vector<interop::CppDeferredFunctionCandidate> deferred;
    };

    struct IncrementalFunctionBase
    {
        const void* nameLookup = nullptr;
        std::vector<std::string> demandSignatures; // sorted unique canonical signatures
        FunctionResult result;
    };

    // A stored result for exactly this call key, or nullptr.
    const FunctionResult* findFunctions(const std::string& key) const;
    const std::vector<NamespaceStateSymbol>* findGlobals(const std::string& key) const;

    const IncrementalFunctionBase* incrementalFunctionBase() const noexcept
    {
        return incrementalBase_ ? &*incrementalBase_ : nullptr;
    }

    // Stores a complete provider result (only after the provider succeeded). One entry per provider: a round
    // only ever asks again for the previous round's call.
    void storeFunctions(std::string key, FunctionResult result);
    void storeIncrementalFunctionBase(IncrementalFunctionBase base);
    void storeGlobals(std::string key, std::vector<NamespaceStateSymbol> result);

    void clear();

private:
    std::optional<std::pair<std::string, FunctionResult>> functions_;
    std::optional<IncrementalFunctionBase> incrementalBase_;
    std::optional<std::pair<std::string, std::vector<NamespaceStateSymbol>>> globals_;
};
} // namespace nativesharp::frontend
