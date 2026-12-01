#include "ClangThreadLocalAccess.h"
#include "nativesharp/Interop/CppThreadLocalSymbols.h"

#include <clang/AST/ASTContext.h>
#include <clang/AST/Attr.h>
#include <clang/AST/Decl.h>
#include <clang/AST/Mangle.h>
#include <clang/Basic/Linkage.h>
#include <llvm/ADT/SmallString.h>
#include <llvm/Support/raw_ostream.h>

namespace nativesharp::interop::detail
{
namespace
{
// ItaniumCXXABI::isEmittedWithConstantInitializer: the variable is known to be initialized by a constant in every
// translation unit that defines it.
bool emittedWithConstantInitializer(const clang::VarDecl& variable, clang::ASTContext& context)
{
    if (variable.hasAttr<clang::ConstInitAttr>())
    {
        return true;
    }
    if (variable.isWeak())
    {
        return false;
    }
    if (variable.hasAttr<clang::SelectAnyAttr>())
    {
        return false;
    }
    const clang::VarDecl* initializing = variable.getInitializingDeclaration();
    if (initializing == nullptr)
    {
        return false;
    }
    if (!initializing->hasInit())
    {
        return true;
    }
    if (clang::isUniqueGVALinkage(context.GetGVALinkageForVariable(&variable)))
    {
        return initializing->evaluateValue() != nullptr;
    }
    return initializing->hasConstantInitialization();
}
}

ClangThreadLocalAccess clangThreadLocalAccess(const clang::VarDecl& variable, clang::ASTContext& context)
{
    if (variable.getTLSKind() != clang::VarDecl::TLS_Dynamic)
    {
        return ClangThreadLocalAccess::Direct;
    }
    const clang::VarDecl& latest = *variable.getMostRecentDecl();
    const bool destroyed = latest.needsDestruction(context) != clang::QualType::DK_none;
    if (!destroyed && emittedWithConstantInitializer(latest, context))
    {
        return ClangThreadLocalAccess::Direct;
    }
    if (!clang::isUniqueGVALinkage(context.GetGVALinkageForVariable(&latest)))
    {
        return ClangThreadLocalAccess::WrapperWithoutInitializer;
    }
    return ClangThreadLocalAccess::Wrapper;
}

bool clangThreadWrapperSymbolMatches(const clang::VarDecl& variable, clang::MangleContext& mangler,
                                     std::string_view symbol)
{
    auto* itanium = llvm::dyn_cast<clang::ItaniumMangleContext>(&mangler);
    if (itanium == nullptr)
    {
        return false;
    }
    llvm::SmallString<128> wrapper;
    llvm::raw_svector_ostream stream(wrapper);
    itanium->mangleItaniumThreadLocalWrapper(&variable, stream);
    return wrapper.str() == cppThreadWrapperSymbol(symbol);
}
}
