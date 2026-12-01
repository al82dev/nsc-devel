#pragma once

#include <string_view>

namespace clang { class ASTContext; class MangleContext; class VarDecl; }

namespace nativesharp::interop::detail
{
// How code outside the defining library reaches a C/C++ thread-local variable under the Itanium C++ ABI.
enum class ClangThreadLocalAccess
{
    // Not thread-local, or constant-initialized storage without destruction (C `_Thread_local`, `__thread`):
    // the variable itself is accessed.
    Direct,
    // A C++ `thread_local` that may need dynamic initialization or destruction: each access calls its TLS wrapper
    // function (`_ZTW<name>`), which calls the library's initialization function (`_ZTH<name>`) when there is one.
    Wrapper,
    // Such a variable with vague linkage (an inline variable or a template static member): its initialization is
    // emitted only by the translation units that use it, so no library provides it.
    WrapperWithoutInitializer
};

// The access Clang uses for variable (ItaniumCXXABI::usesThreadWrapperFunction).
ClangThreadLocalAccess clangThreadLocalAccess(const clang::VarDecl& variable, clang::ASTContext& context);

// Whether Clang names the TLS wrapper function of variable as cppThreadWrapperSymbol(symbol) derives it from the
// variable's symbol (not so for a C-linkage variable inside a namespace).
bool clangThreadWrapperSymbolMatches(const clang::VarDecl& variable, clang::MangleContext& mangler,
                                     std::string_view symbol);
}
