#pragma once

// EN: AB0 S4 (T091). The declarations of one translation unit that the code generators of ClangSession need again
//     and again, kept while the AST does not change: the deferred definitions offerVagueLinkageDefinitions offers
//     (in its order), the top-level declarations (in order, and by name), the functions of the top-level linkage
//     specifications, the visit sequence of the member-thunk closure walk, and, on demand, mangled name ->
//     declaration (T101).
//
//     Identity (gate 11). An index is tied to one ASTContext and to a key: the session generation (T04), the number
//     of errors of the context's diagnostics, the total memory of the AST allocator, and an allocation probe. The
//     probe is one byte allocated from the AST allocator at every check; when the next probe is the byte right after
//     the previous one, nothing was allocated in between, so no declaration, body, attribute or specialization was
//     created (every one of them is allocated there). Any difference rebuilds the index. A state change that
//     allocates nothing and reports no error (none is known) would not be seen: written down in AB0-results.md.
//     Every list keeps the order of the walk it replaces, so the generators receive the same declarations in the
//     same order.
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
} // namespace clang

namespace llvm
{
class Module;
}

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
    // AB0 T201: the function templates declared in the translation unit, its namespaces, linkage specifications
    // and export declarations, in the order of the X2 walk of emitCppInlineModuleLocked, which reads their
    // specializations itself (those change with every instantiation).
    const std::vector<const clang::Decl*>& namespaceFunctionTemplates();
    // T101: the deferred definition with this mangled name (any of its manglings), or null.
    clang::Decl* findByMangledName(std::string_view mangled);

    // T102 (S4b): offers `requested`, emits, and while the module declares functions or globals without a
    // definition that are deferred definitions of this index, offers those too and emits again with a new
    // generator. `emit` builds one module from the declarations it is given (a new CodeGenerator each time).
    // Returns the last module, or null when `emit` fails. Not wired into emission (bounded option, T102).
    std::unique_ptr<llvm::Module>
    emitReachableFixedPoint(std::vector<clang::Decl*> requested,
                            const std::function<std::unique_ptr<llvm::Module>(const std::vector<clang::Decl*>&)>& emit,
                            std::size_t maxRounds = 64);

private:
    struct Key
    {
        const clang::ASTContext* context = nullptr;
        std::uint64_t generation = 0;
        unsigned errors = 0;
        std::size_t totalMemory = 0;
        const char* probe = nullptr;
    };

    // One byte from the AST allocator; see the class comment.
    static const char* probe(const clang::ASTContext& context);
    void clearParts();
    // After a part was built: when the build allocated in the AST, the other parts no longer match the AST.
    void settleAfterBuild(const char* before, int keptPart);

    clang::ASTContext* context_ = nullptr;
    std::optional<Key> key_;

    std::optional<std::vector<clang::Decl*>> vague_;
    std::optional<std::vector<clang::Decl*>> topLevel_;
    std::optional<std::unordered_map<std::string, std::vector<clang::Decl*>>> named_;
    std::optional<std::vector<LinkageEntry>> linkage_;
    std::optional<std::vector<const clang::Decl*>> memberVisit_;
    std::optional<std::vector<const clang::Decl*>> functionTemplates_;
    std::optional<std::unordered_map<std::string, clang::Decl*>> mangled_;
};
} // namespace nativesharp::interop
