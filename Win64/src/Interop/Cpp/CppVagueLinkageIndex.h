#pragma once

// EN: AB0 S4 (T091). The declarations of one translation unit that the code generators of ClangSession need again
//     and again, kept while the AST does not change: the deferred definitions offerVagueLinkageDefinitions offers
//     (in its order), the top-level declarations (in order, and by name), the functions of the top-level linkage
//     specifications, the visit sequence of the member-thunk closure walk, and, on demand, mangled name ->
// ES: AB0 S4 (T091). Las declaraciones de una unidad que los generadores de codigo de ClangSession piden una y otra
//     vez, guardadas mientras el AST no cambie, con la identidad descrita arriba.

#include <cstddef>
#include <cstdint>
#include <functional>
#include <memory>
#include <optional>
#include <span>
#include <string>
#include <string_view>
#include <unordered_map>
#include <vector>

namespace clang
{
class ASTContext;
class Decl;
}

namespace llvm { class Module; }

namespace nativesharp::interop
{
class CppVagueLinkageIndex
{
public:
    // A top-level function, or a function declared directly in a top-level linkage specification (`extern "C"`),
    // in translation-unit order.
    struct LinkageEntry
    {
        clang::Decl* declaration = nullptr;
        bool insideLinkageSpecification = false;
    };

    // Makes the index current for `context` at `generation`: kept when the key is unchanged, cleared otherwise.
    // Returns true when the kept index is reused.
    bool refresh(clang::ASTContext& context, std::uint64_t generation);

    // The definitions offerVagueLinkageDefinitions offers, in its order and with its selection rules (each once).
    const std::vector<clang::Decl*>& vagueLinkageDefinitions();
    // The translation unit's own declarations, in order.
    const std::vector<clang::Decl*>& topLevelDeclarations();
    // The top-level named declarations whose getNameAsString() is `name`, in order.
    std::span<clang::Decl* const> topLevelNamed(std::string_view name);
    const std::vector<LinkageEntry>& topLevelAndLinkageFunctions();
    // The declarations the T15-014 closure walk of the member thunks visits (scopes, function template
    // specializations, complete class template specializations, namespaces, linkage specifications, export
    // declarations, defined non-dependent records), in its order; the caller applies its own selection.
    const std::vector<const clang::Decl*>& memberClosureVisitSequence();
