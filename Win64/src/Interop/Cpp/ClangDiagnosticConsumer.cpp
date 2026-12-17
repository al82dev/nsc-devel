#include "ClangSessionSupport.h"

#include <clang/AST/ASTContext.h>
#include <clang/AST/Decl.h>
#include <clang/AST/DeclCXX.h>
#include <clang/AST/DeclarationName.h>
#include <clang/Basic/DiagnosticIDs.h>
#include <clang/Basic/DiagnosticSema.h>
#include <clang/Basic/LangOptions.h>
#include <clang/Basic/OperatorKinds.h>
#include <clang/Basic/SourceManager.h>
#include <clang/Basic/TargetInfo.h>
#include <clang/Frontend/CompilerInstance.h>
#include <clang/Lex/Lexer.h>
#include <clang/Sema/Sema.h>
#include <llvm/ADT/SmallString.h>

#include <filesystem>
#include <optional>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

namespace nativesharp::interop::detail
{
namespace
{
std::filesystem::path pathFromUtf8(const char* text)
{
    const std::string_view bytes(text);
    return std::filesystem::path(std::u8string(reinterpret_cast<const char8_t*>(bytes.data()), bytes.size()));
}

bool isBuiltinClangVectorOperator(clang::OverloadedOperatorKind op) noexcept
{
    switch (op)
    {
    case clang::OO_Plus:
    case clang::OO_Minus:
    case clang::OO_Star:
    case clang::OO_Slash:
    case clang::OO_Percent:
    case clang::OO_Amp:
    case clang::OO_Pipe:
    case clang::OO_Caret:
    case clang::OO_Tilde:
    case clang::OO_LessLess:
    case clang::OO_GreaterGreater:
        return true;
    default:
        return false;
    }
}

bool lookupVectorTypedefInContext(clang::ASTContext& astContext, const clang::DeclContext* startContext,
                                  const std::vector<std::string>& path)
{
    if (path.empty())
    {
        return false;
    }
    const auto resolveFrom = [&](const clang::DeclContext* dc) -> bool
    {
        const clang::DeclContext* current = dc;
        for (std::size_t i = 0; i + 1 < path.size(); ++i)
        {
            const auto identIt = astContext.Idents.find(path[i]);
            if (identIt == astContext.Idents.end())
            {
                return false;
            }
            const clang::DeclContext* next = nullptr;
            for (const clang::NamedDecl* decl : current->lookup(clang::DeclarationName(identIt->second)))
            {
                if (const auto* ns = llvm::dyn_cast<clang::NamespaceDecl>(decl))
                {
                    next = ns;
                    break;
                }
                if (const auto* rec = llvm::dyn_cast<clang::RecordDecl>(decl))
                {
                    next = rec;
                    break;
                }
            }
            if (!next)
            {
                return false;
            }
            current = next;
        }
        const auto identIt = astContext.Idents.find(path.back());
        if (identIt == astContext.Idents.end())
        {
            return false;
        }
        for (const clang::NamedDecl* decl : current->lookup(clang::DeclarationName(identIt->second)))
        {
            if (const auto* td = llvm::dyn_cast<clang::TypedefNameDecl>(decl))
            {
                const clang::QualType canonical = td->getUnderlyingType().getCanonicalType();
                if (!canonical.isNull() && canonical->isVectorType())
                {
                    return true;
                }
            }
        }
        return false;
    };

    for (const clang::DeclContext* dc = startContext; dc != nullptr; dc = dc->getParent())
    {
        const clang::DeclContext* redecl = dc->getRedeclContext();
        if (resolveFrom(redecl))
        {
            return true;
        }
        for (const clang::UsingDirectiveDecl* ud : redecl->using_directives())
        {
            if (const auto* ns = ud->getNominatedNamespace())
            {
                if (resolveFrom(ns))
                {
                    return true;
                }
            }
        }
    }
    return false;
}

// EN: H-1. On MSVC targets (`*-windows-msvc`), Clang defines `_MSC_VER` for SDK/STL compatibility while
//     defining `__m64`/`__m128*`/`__m256*`/`__m512*` as Clang vector types rather than MSVC unions.
//     Headers written for cl.exe (such as OgreMathlibSSE2.h) therefore declare redundant free operators
//     (`operator+`, `operator-`, `operator*`, `operator/`, ...) on those SIMD types, which Clang rejects
//     under [over.oper] even though Clang already provides built-in vector operators for those exact ops.
//     Detect that specific case so only redundant MSVC SIMD vector operator overloads are tolerated,
//     while genuine invalid operator overloads (e.g. `operator+(int, int)`) still fail normally.
// ES: H-1. En destinos MSVC, Clang define `_MSC_VER` pero `__m128*`/`__m256*` son tipos vectoriales en vez
//     de uniones; los operadores SIMD redundantes de encabezados escritos para cl.exe se toleran cuando
//     al menos un parametro es un tipo vectorial de Clang y el operador ya es nativo en vectores.
bool isMsvcVectorBuiltinOperatorOverload(clang::CompilerInstance* compiler, const clang::Diagnostic& info)
{
    if (!compiler || !compiler->getLangOpts().CPlusPlus || !compiler->hasASTContext() || !compiler->hasSema() ||
        !info.hasSourceManager() || !info.getLocation().isValid())
    {
        return false;
    }
    if (!compiler->getTarget().getTriple().isWindowsMSVCEnvironment())
    {
        return false;
    }
    if (info.getID() != clang::diag::err_operator_overload_needs_class_or_enum)
    {
        return false;
    }
    if (info.getNumArgs() < 1 || info.getArgKind(0) != clang::DiagnosticsEngine::ak_declarationname)
    {
        return false;
    }
    const auto declName = clang::DeclarationName::getFromOpaqueInteger(info.getRawArg(0));
    if (!isBuiltinClangVectorOperator(declName.getCXXOverloadedOperator()))
    {
        return false;
    }

    const auto& sm = info.getSourceManager();
    const clang::SourceLocation spellingLoc = sm.getSpellingLoc(info.getLocation());
    if (spellingLoc.isInvalid())
    {
        return false;
    }
    const auto [fid, offset] = sm.getDecomposedLoc(spellingLoc);
    bool invalid = false;
    const llvm::StringRef buffer = sm.getBufferData(fid, &invalid);
    if (invalid || offset >= buffer.size())
    {
        return false;
    }

    clang::Lexer lexer(sm.getLocForStartOfFile(fid), compiler->getLangOpts(), buffer.data(), buffer.data() + offset,
                       buffer.data() + buffer.size());
    clang::Token tok;
    bool foundParen = false;
    for (unsigned step = 0; step < 16; ++step)
    {
        if (lexer.LexFromRawLexer(tok))
        {
            break;
        }
        if (tok.is(clang::tok::l_paren))
        {
            foundParen = true;
            break;
        }
        if (tok.isOneOf(clang::tok::semi, clang::tok::l_brace, clang::tok::eof))
        {
            break;
        }
    }
    if (!foundParen)
    {
        return false;
    }

    auto& astContext = compiler->getASTContext();
    const clang::DeclContext* curContext = compiler->getSema().CurContext;
    if (!curContext)
    {
        curContext = astContext.getTranslationUnitDecl();
    }

    int parenDepth = 1;
    bool afterColonColon = false;
    std::vector<std::string> currentPath;
    auto checkCurrentPath = [&]() -> bool
    {
        if (currentPath.empty())
        {
            return false;
        }
        const bool ok = lookupVectorTypedefInContext(astContext, curContext, currentPath);
        currentPath.clear();
        return ok;
    };
    for (unsigned step = 0; step < 64 && parenDepth > 0; ++step)
    {
        if (lexer.LexFromRawLexer(tok))
        {
            break;
        }
        if (tok.is(clang::tok::eof))
        {
            break;
        }
        if (tok.is(clang::tok::l_paren))
        {
            afterColonColon = false;
            if (checkCurrentPath())
            {
                return true;
            }
            ++parenDepth;
            continue;
        }
        if (tok.is(clang::tok::r_paren))
        {
            afterColonColon = false;
            if (checkCurrentPath())
            {
                return true;
            }
            --parenDepth;
            continue;
        }
        if (parenDepth != 1)
        {
            continue;
        }
        if (tok.is(clang::tok::raw_identifier))
        {
            const llvm::StringRef spelling = tok.getRawIdentifier();
            if (spelling == "const" || spelling == "volatile" || spelling == "struct" || spelling == "class" ||
                spelling == "union" || spelling == "typename" || spelling == "unsigned" || spelling == "signed" ||
                spelling == "long" || spelling == "short" || spelling == "int" || spelling == "float" ||
                spelling == "double" || spelling == "char" || spelling == "void" || spelling == "bool")
            {
                afterColonColon = false;
                if (checkCurrentPath())
                {
                    return true;
                }
                continue;
            }
            if (!currentPath.empty() && !afterColonColon)
            {
                // A second adjacent identifier without `::` is the parameter name (`ArrayReal l`).
                if (checkCurrentPath())
                {
                    return true;
                }
            }
            afterColonColon = false;
            currentPath.emplace_back(spelling.data(), spelling.size());
            continue;
        }
        if (tok.is(clang::tok::coloncolon))
        {
            // Keep accumulating qualified name segments (`Ogre::ArrayReal`).
            afterColonColon = true;
            continue;
        }
        afterColonColon = false;
        if (checkCurrentPath())
        {
            return true;
        }
    }
    return checkCurrentPath();
}
} // namespace

DiagnosticCollector::DiagnosticCollector(std::vector<CppSessionDiagnostic>& diagnostics) : diagnostics_(diagnostics)
{
}

void DiagnosticCollector::HandleDiagnostic(clang::DiagnosticsEngine::Level level, const clang::Diagnostic& info)
{
    if (level == clang::DiagnosticsEngine::Error && isMsvcVectorBuiltinOperatorOverload(compiler_, info))
    {
        if (!hasRealError_)
        {
            auto* diags = const_cast<clang::DiagnosticsEngine*>(info.getDiags());
            if (diags && !diags->hasFatalErrorOccurred())
            {
                diags->Reset(/*soft=*/true);
            }
        }
        return;
    }
    clang::DiagnosticConsumer::HandleDiagnostic(level, info);
    if (level == clang::DiagnosticsEngine::Ignored)
    {
        return;
    }
    if (level == clang::DiagnosticsEngine::Error || level == clang::DiagnosticsEngine::Fatal)
    {
        hasRealError_ = true;
    }
    CppSessionDiagnostic diagnostic;
    switch (level)
    {
    case clang::DiagnosticsEngine::Note:
        diagnostic.severity = CppSessionDiagnosticSeverity::Note;
        break;
    case clang::DiagnosticsEngine::Remark:
        diagnostic.severity = CppSessionDiagnosticSeverity::Remark;
        break;
    case clang::DiagnosticsEngine::Warning:
        diagnostic.severity = CppSessionDiagnosticSeverity::Warning;
        break;
    case clang::DiagnosticsEngine::Fatal:
        diagnostic.severity = CppSessionDiagnosticSeverity::Fatal;
        break;
    default:
        diagnostic.severity = CppSessionDiagnosticSeverity::Error;
        break;
    }
    llvm::SmallString<256> message;
    info.FormatDiagnostic(message);
    diagnostic.message = std::string(message.str());
    diagnostic.originalId = info.getID();
    // EN: Item 1.2. Keep the Clang option that controls the diagnostic and its fix-its, as Clang prints them.
    // ES: Item 1.2. Conservar la opcion de Clang que controla el diagnostico y sus fix-its, como los imprime Clang.
    if (level == clang::DiagnosticsEngine::Warning || level == clang::DiagnosticsEngine::Error)
    {
        const auto option = info.getDiags()->getDiagnosticIDs()->getWarningOptionForDiag(info.getID());
        if (!option.empty())
        {
            diagnostic.message += " [-W" + option.str() + "]";
        }
    }
    if (info.hasSourceManager())
    {
        for (const auto& fix : info.getFixItHints())
        {
            if (fix.RemoveRange.isInvalid())
            {
                continue;
            }
            const auto at = info.getSourceManager().getPresumedLoc(fix.RemoveRange.getBegin());
            CppSessionDiagnostic hint;
            hint.severity = CppSessionDiagnosticSeverity::Note;
            hint.message = fix.CodeToInsert.empty() ? "fix-it: remove this text"
                                                    : "fix-it: insert or replace with '" + fix.CodeToInsert + "'";
            if (at.isValid())
            {
                hint.location = CppSourcePoint{pathFromUtf8(at.getFilename()), at.getLine(), at.getColumn()};
            }
            diagnostic.notes.push_back(std::move(hint));
        }
    }
    if (info.hasSourceManager() && info.getLocation().isValid())
    {
        const auto location = info.getSourceManager().getPresumedLoc(info.getLocation());
        if (location.isValid())
        {
            diagnostic.location =
                CppSourcePoint{pathFromUtf8(location.getFilename()), location.getLine(), location.getColumn()};
        }
        // EN: Item 1.8. The macro expansion chain and the include chain of the diagnostic, as Clang prints them.
        // ES: Item 1.8. La cadena de expansion de macros y la de includes del diagnostico, como las imprime Clang.
        if (level != clang::DiagnosticsEngine::Note)
        {
            const auto& sources = info.getSourceManager();
            const auto point = [&](clang::SourceLocation at) -> std::optional<CppSourcePoint>
            {
                const auto presumed = sources.getPresumedLoc(at);
                if (!presumed.isValid())
                {
                    return std::nullopt;
                }
                return CppSourcePoint{pathFromUtf8(presumed.getFilename()), presumed.getLine(), presumed.getColumn()};
            };
            auto at = info.getLocation();
            for (unsigned depth = 0; at.isMacroID() && depth < 16; ++depth)
            {
                static const clang::LangOptions languageOptions;
                const auto name = clang::Lexer::getImmediateMacroName(at, sources, languageOptions);
                CppSessionDiagnostic note;
                note.severity = CppSessionDiagnosticSeverity::Note;
                note.message = "expanded from macro '" + name.str() + "'";
                note.location = point(sources.getSpellingLoc(at));
                at = sources.getImmediateMacroCallerLoc(at);
                if (!name.empty())
                {
                    diagnostic.notes.push_back(std::move(note));
                }
            }
            auto include = location.isValid() ? location.getIncludeLoc() : clang::SourceLocation{};
            for (unsigned depth = 0; include.isValid() && depth < 64; ++depth)
            {
                const auto presumed = sources.getPresumedLoc(include);
                if (!presumed.isValid())
                {
                    break;
                }
                CppSessionDiagnostic note;
                note.severity = CppSessionDiagnosticSeverity::Note;
                note.message = "in file included from here";
                note.location =
                    CppSourcePoint{pathFromUtf8(presumed.getFilename()), presumed.getLine(), presumed.getColumn()};
                diagnostic.notes.push_back(std::move(note));
                include = presumed.getIncludeLoc();
            }
        }
    }
    if (level == clang::DiagnosticsEngine::Note && !diagnostics_.empty())
    {
        diagnostics_.back().notes.push_back(std::move(diagnostic));
    }
    else
    {
        diagnostics_.push_back(std::move(diagnostic));
    }
}
} // namespace nativesharp::interop::detail
