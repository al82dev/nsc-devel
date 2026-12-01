#include "ClangSessionSupport.h"

#include <clang/AST/ASTContext.h>
#include <clang/AST/DeclTemplate.h>
#include <clang/AST/PrettyPrinter.h>

#include <cstdint>

namespace nativesharp::interop::detail
{
// EN: T13-004. A class template specialization declared at namespace scope is an imported record whose
//     NativeSharp name is its template name followed by a hash of its canonical C++ type: the same name in
//     every session that sees the same specialization, and an identifier NativeSharp can bind.
// ES: T13-004. Una especializacion de plantilla de clase declarada en un namespace es un record importado
//     cuyo nombre NativeSharp es el de su plantilla seguido de un hash de su tipo C++ canonico: el mismo
//     nombre en toda sesion que ve la misma especializacion, y un identificador que NativeSharp enlaza.
std::optional<std::string> cppSpecializationName(const clang::ClassTemplateSpecializationDecl& specialization)
{
    if (llvm::isa<clang::ClassTemplatePartialSpecializationDecl>(specialization) ||
        specialization.isDependentContext() || !specialization.getIdentifier()) return std::nullopt;
    for (const auto* parent = specialization.getDeclContext(); parent; parent = parent->getParent())
        if (!parent->isNamespace() && !parent->isTranslationUnit() && !llvm::isa<clang::LinkageSpecDecl>(parent) &&
            !llvm::isa<clang::ExportDecl>(parent)) return std::nullopt;
    auto& context = specialization.getASTContext();
    clang::PrintingPolicy policy(context.getLangOpts());
    policy.SuppressTagKeyword = true;
    policy.FullyQualifiedName = true;
    const auto spelling = clang::QualType(context.getCanonicalTagType(&specialization)).getAsString(policy);
    if (spelling.find("(anonymous") != std::string::npos || spelling.find("(lambda") != std::string::npos)
        return std::nullopt;
    std::uint64_t hash = 1469598103934665603ULL;
    for (const unsigned char c : spelling) { hash ^= c; hash *= 1099511628211ULL; }
    static constexpr char digits[] = "0123456789abcdef";
    std::string name = specialization.getNameAsString() + "__t";
    for (int shift = 60; shift >= 0; shift -= 4) name.push_back(digits[(hash >> shift) & 0xF]);
    return name;
}

// T13-004: the qualified name Clang gives the members of a specialization, without the member name.
// T13-004: el nombre calificado que Clang da a los miembros de una especializacion, sin el del miembro.
std::string cppSpecializationQualifiedName(const clang::ClassTemplateSpecializationDecl& specialization)
{
    for (const auto* declaration : specialization.decls())
        if (const auto* injected = llvm::dyn_cast<clang::CXXRecordDecl>(declaration);
            injected && injected->isInjectedClassName())
        {
            auto name = injected->getQualifiedNameAsString();
            const auto suffix = "::" + injected->getNameAsString();
            if (name.size() > suffix.size() && name.ends_with(suffix)) name.resize(name.size() - suffix.size());
            return name;
        }
    return specialization.getQualifiedNameAsString();
}
}
