#include "nativesharp/Interop/CppClangSessionFactory.h"
#include "nativesharp/Interop/CppRegCallAbiValidation.h"
#include "nativesharp/Interop/CppMemberThunk.h"
#include "../Internal/ClangAbiPlan.h"
#include "ClangSessionSupport.h"
#include "CppVagueLinkageIndex.h"
#include "nativesharp/Interop/CppPrecompiledHeader.h"
#include "../../Basic/PhaseCounters.h"
#include "nativesharp/Basic/DiagnosticTrace.h"
#include "nativesharp/Basic/DiagnosticTraceScope.h"
#include "nativesharp/Basic/HeapIntegrityCheck.h"
#include "nativesharp/Basic/Sha256.h"
#include "nativesharp/Basic/TransparentStringHash.h"

#include <clang/AST/DeclFriend.h>
#include <llvm/IR/Constants.h>
#include <llvm/IR/GlobalAlias.h>
#include <clang/AST/ASTContext.h>
#include <clang/AST/ASTStructuralEquivalence.h>
#include <clang/AST/Attr.h>
#include <clang/AST/CXXInheritance.h>
#include <clang/AST/Decl.h>
#include <clang/AST/DeclCXX.h>
#include <clang/AST/DeclTemplate.h>
#include <clang/AST/DeclGroup.h>
#include <clang/AST/Mangle.h>
#include <clang/AST/ODRHash.h>
#include <clang/AST/RecordLayout.h>
#include <clang/AST/Expr.h>
#include <clang/AST/ExprCXX.h>
#include <clang/Basic/Builtins.h>
#include <clang/Basic/Diagnostic.h>
#include <clang/Basic/DiagnosticSema.h>
#include <clang/Basic/SourceManager.h>
#include <clang/Basic/TargetInfo.h>
#include <clang/Basic/TargetOptions.h>
#include <clang/CodeGen/CodeGenABITypes.h>
#include <clang/CodeGen/ModuleBuilder.h>
#include <clang/Frontend/ASTUnit.h>
#include <clang/Lex/MacroInfo.h>
#include <clang/Lex/Preprocessor.h>
#include <clang/Sema/Scope.h>
#include <clang/Sema/Sema.h>
#include <clang/Sema/Initialization.h>
#include <clang/Sema/TemplateDeduction.h>
#include <clang/Sema/Template.h>
#include <clang/Tooling/Tooling.h>
#include <clang/UnifiedSymbolResolution/USRGeneration.h>
#include <llvm/ADT/SmallString.h>
#include <llvm/Support/Path.h>
#include <llvm/ADT/APFloat.h>
#include <llvm/Bitcode/BitcodeWriter.h>
#include <llvm/IR/LLVMContext.h>
#include <llvm/IR/Module.h>
#include <llvm/IR/IRBuilder.h>
#include <llvm/IR/Intrinsics.h>
#include <llvm/IR/Verifier.h>
#include <llvm/Linker/Linker.h>
#include <llvm/Support/VirtualFileSystem.h>
#include <llvm/Demangle/Demangle.h>
#include <llvm/Support/raw_ostream.h>
#include <llvm/Support/Process.h>

#include <algorithm>
#include <cctype>
#include <cerrno>
#include <cmath>
#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <filesystem>
#include <functional>
#include <iterator>
#include <limits>
#include <map>
#include <mutex>
#include <set>
#include <span>
#include <string_view>
#include <tuple>
#include <future>
#include <unordered_map>
#include <unordered_set>
#include <utility>

namespace nativesharp::interop
{
namespace
{
// EN: MG1. A mangle context whose diagnostics go to an engine of its own. NSC mangles every declaration it
//     indexes, and Clang reports some it cannot mangle yet ("cannot mangle this decltype() yet") as errors. On
//     the session's engine those errors counted toward Clang's error limit: past it Clang reports "too many
//     errors emitted" as fatal, and from then on Sema rejects every later template instantiation of the session
//     with no diagnostic. The name Clang produces is the same; only the report is kept apart.
// ES: MG1. Un contexto de mangling cuyos diagnosticos van a un motor propio. NSC hace mangling de cada
//     declaracion que indexa, y Clang informa como error algunas que aun no sabe (decltype). En el motor de la
//     sesion contaban para el limite de errores; al pasarlo, el error fatal hacia que Sema rechazara en silencio
//     toda instanciacion posterior de la sesion.
std::unique_ptr<clang::MangleContext> createSessionMangleContext(clang::ASTContext& context)
{
    struct QuietDiagnostics
    {
        clang::DiagnosticOptions options;
        clang::IgnoringDiagConsumer consumer;
        clang::DiagnosticsEngine engine{clang::DiagnosticIDs::create(), options, &consumer, false};
    };

    thread_local QuietDiagnostics quiet;
    quiet.engine.Reset();
    if (context.getTargetInfo().getCXXABI().isMicrosoft())
    {
        return std::unique_ptr<clang::MangleContext>(clang::MicrosoftMangleContext::create(context, quiet.engine));
    }
    return std::unique_ptr<clang::MangleContext>(clang::ItaniumMangleContext::create(context, quiet.engine));
}

// TR1: NSC_TRACE_CPP_EMIT=1 writes each step of the C++ definitions NSC asks Clang to emit to stderr, flushed at
//     once, so a crash inside Clang's code generator is located at the definition being emitted.
bool cppEmissionTraced()
{
    static const bool traced = []
    {
        const auto value = llvm::sys::Process::GetEnv("NSC_TRACE_CPP_EMIT");
        return value.has_value() && !value->empty() && *value != "0";
    }();
    return traced;
}

// UM1: whether a member function of a class template specialization is declared by its template without a
//     definition in the translation unit, so that no implicit instantiation can define it.
bool undefinedTemplateMember(const clang::CXXMethodDecl& method)
{
    if (method.isDefined() || method.isDeleted() || method.isDefaulted() || method.isPureVirtual())
    {
        return false;
    }
    if (method.getTemplateSpecializationKind() != clang::TSK_ImplicitInstantiation)
    {
        return false;
    }
    const clang::FunctionDecl* pattern = method.getInstantiatedFromMemberFunction();
    return pattern != nullptr && !pattern->isDefined();
}

void traceCppEmission(const std::string& text)
{
    if (!cppEmissionTraced())
    {
        return;
    }
    std::fprintf(stderr, "-- NSC cpp-emit: %s\n", text.c_str());
    std::fflush(stderr);
}

std::optional<std::string> declarationUsr(const clang::Decl* declaration)
{
    if (!declaration)
    {
        return std::nullopt;
    }
    llvm::SmallString<128> value;
    if (clang::index::generateUSRForDecl(declaration->getCanonicalDecl(), value) || value.empty())
    {
        return std::nullopt;
    }
    return std::string(value.str());
}

// EN: T13-004. A class template specialization declared at namespace scope is an imported record whose
//     NativeSharp name is its template name followed by a hash of its canonical C++ type: the same name in
//     every session that sees the same specialization, and an identifier NativeSharp can bind.
// ES: T13-004. Una especializacion de plantilla de clase declarada en un namespace es un record importado
//     cuyo nombre NativeSharp es el de su plantilla seguido de un hash de su tipo C++ canonico: el mismo
//     nombre en toda sesion que ve la misma especializacion, y un identificador que NativeSharp enlaza.
std::optional<std::string> cppSpecializationName(const clang::ClassTemplateSpecializationDecl& specialization)
{
    if (llvm::isa<clang::ClassTemplatePartialSpecializationDecl>(specialization) ||
        specialization.isDependentContext() || !specialization.getIdentifier())
    {
        return std::nullopt;
    }
    for (const auto* parent = specialization.getDeclContext(); parent; parent = parent->getParent())
    {
        if (!parent->isNamespace() && !parent->isTranslationUnit() && !llvm::isa<clang::LinkageSpecDecl>(parent) &&
            !llvm::isa<clang::ExportDecl>(parent))
        {
            return std::nullopt;
        }
    }
    auto& context = specialization.getASTContext();
    clang::PrintingPolicy policy(context.getLangOpts());
    policy.SuppressTagKeyword = true;
    policy.FullyQualifiedName = true;
    const auto spelling = clang::QualType(context.getCanonicalTagType(&specialization)).getAsString(policy);
    if (spelling.find("(anonymous") != std::string::npos || spelling.find("(lambda") != std::string::npos)
    {
        return std::nullopt;
    }
    std::uint64_t hash = 1469598103934665603ULL;
    for (const unsigned char c : spelling)
    {
        hash ^= c;
        hash *= 1099511628211ULL;
    }
    static constexpr char digits[] = "0123456789abcdef";
    std::string name = specialization.getNameAsString() + "__t";
    for (int shift = 60; shift >= 0; shift -= 4)
    {
        name.push_back(digits[(hash >> shift) & 0xF]);
    }
    return name;
}

// T13-004: the qualified name Clang gives the members of a specialization, without the member name.
// T13-004: el nombre calificado que Clang da a los miembros de una especializacion, sin el del miembro.
std::string cppSpecializationQualifiedName(const clang::ClassTemplateSpecializationDecl& specialization)
{
    for (const auto* declaration : specialization.decls())
    {
        if (const auto* injected = llvm::dyn_cast<clang::CXXRecordDecl>(declaration);
            injected && injected->isInjectedClassName())
        {
            auto name = injected->getQualifiedNameAsString();
            const auto suffix = "::" + injected->getNameAsString();
            if (name.size() > suffix.size() && name.ends_with(suffix))
            {
                name.resize(name.size() - suffix.size());
            }
            return name;
        }
    }
    // QN1: a specialization that is only declared (`template <> struct S<int>;`) has no injected class name. Its name
    //     is spelled the way Clang spells a specialization that encloses a member (the template name, then its
    //     arguments printed against the template's parameters), so a session that only declares the specialization
    //     and one that defines it give it the same qualified name.
    std::string name;
    llvm::raw_string_ostream stream(name);
    const auto policy = specialization.getASTContext().getPrintingPolicy();
    specialization.printQualifiedName(stream, policy);
    clang::printTemplateArgumentList(stream, specialization.getTemplateArgs().asArray(), policy,
                                     specialization.getSpecializedTemplate()->getTemplateParameters());
    return stream.str();
}

// EN: T19-036. The NativeSharp name of a record that encloses another: a class template specialization at
//     namespace scope is named as when it is imported itself (T13-004), so the records nested in it keep an exact
//     identity; another specialization has none.
// ES: T19-036. El nombre NativeSharp de un record que encierra a otro: una especializacion de plantilla de clase en
//     un namespace se nombra como cuando se importa ella misma (T13-004), asi que los records anidados en ella
//     conservan una identidad exacta; otra especializacion no tiene ninguno.
std::optional<std::string> cppEnclosingRecordName(const clang::RecordDecl& enclosing)
{
    if (const auto* specialization = llvm::dyn_cast<clang::ClassTemplateSpecializationDecl>(&enclosing))
    {
        return cppSpecializationName(*specialization);
    }
    if (enclosing.getName().empty())
    {
        if (const auto* alias = enclosing.getTypedefNameForAnonDecl())
        {
            return alias->getNameAsString();
        }
    }
    return enclosing.getNameAsString();
}

// EN: T13-004. A class template specialization that the header names (an alias, the signature of a function
//     or method, a field, a variable) is instantiated by Sema, as a C++ translation unit that uses it would
//     do. Clang selects the primary template or a partial or explicit specialization, checks constraints
//     and lays the record out; an instantiation it rejects stays incomplete and is not imported.
// ES: T13-004. Una especializacion de plantilla de clase que nombra el encabezado (un alias, la firma de una
//     funcion o metodo, un campo, una variable) la instancia Sema, como lo haria una unidad de traduccion
//     C++ que la usa. Clang elige la plantilla primaria o una especializacion parcial o explicita, comprueba
//     las restricciones y calcula el layout; una instanciacion que rechaza queda incompleta y no se importa.
// T13-006: with a seed, only the types that the seed record names. / Con semilla, solo los que nombra ese record.
void instantiateNamedSpecializations(clang::ASTContext& context, clang::Sema& sema, clang::QualType seed = {},
                                     clang::SourceLocation seedLocation = {},
                                     std::vector<const clang::CXXRecordDecl*>* touchedSpecializations = nullptr)
{
    std::vector<std::pair<clang::QualType, clang::SourceLocation>> pending;
    std::set<const clang::Type*> visited;
    const auto add = [&](clang::QualType type, clang::SourceLocation location)
    {
        for (int depth = 0; depth < 32 && !type.isNull(); ++depth)
        {
            type = type.getCanonicalType();
            if (type->isDependentType())
            {
                return;
            }
            if (const auto* pointer = type->getAs<clang::PointerType>())
            {
                type = pointer->getPointeeType();
                continue;
            }
            if (const auto* reference = type->getAs<clang::ReferenceType>())
            {
                type = reference->getPointeeType();
                continue;
            }
            if (const auto* array = context.getAsArrayType(type))
            {
                type = array->getElementType();
                continue;
            }
            break;
        }
        if (type.isNull() || !type->getAsCXXRecordDecl() || !visited.insert(type.getTypePtr()).second)
        {
            return;
        }
        pending.emplace_back(type, location);
    };
    std::function<void(const clang::DeclContext&)> visit = [&](const clang::DeclContext& scope)
    {
        for (const auto* declaration : scope.decls())
        {
            if (llvm::isa<clang::NamespaceDecl>(declaration) || llvm::isa<clang::LinkageSpecDecl>(declaration) ||
                llvm::isa<clang::ExportDecl>(declaration))
            {
                visit(*llvm::cast<clang::DeclContext>(declaration));
                continue;
            }
            if (declaration->isInvalidDecl())
            {
                continue;
            }
            if (const auto* alias = llvm::dyn_cast<clang::TypedefNameDecl>(declaration))
            {
                add(alias->getUnderlyingType(), alias->getLocation());
            }
            else if (const auto* function = llvm::dyn_cast<clang::FunctionDecl>(declaration);
                     function && !function->isDependentContext())
            {
                add(function->getReturnType(), function->getLocation());
                for (const auto* parameter : function->parameters())
                {
                    add(parameter->getType(), function->getLocation());
                }
            }
            else if (const auto* variable = llvm::dyn_cast<clang::VarDecl>(declaration);
                     variable && !variable->getDeclContext()->isDependentContext())
            {
                add(variable->getType(), variable->getLocation());
            }
            else if (const auto* record = llvm::dyn_cast<clang::CXXRecordDecl>(declaration);
                     record && record->isThisDeclarationADefinition() && !record->isDependentContext())
            {
                add(context.getCanonicalTagType(record), record->getLocation());
            }
        }
    };
    if (seed.isNull())
    {
        visit(*context.getTranslationUnitDecl());
    }
    else
    {
        add(seed, seedLocation);
    }
    // A C++ translation unit that only names these types would not instantiate them, so an instantiation Clang
    // rejects is not an error of the header: its diagnostics are suppressed and the record stays out.
    // Una unidad C++ que solo nombra estos tipos no los instanciaria: los diagnosticos se suprimen.
    auto& diagnostics = sema.getDiagnostics();
    const bool suppressed = diagnostics.getSuppressAllDiagnostics();
    diagnostics.setSuppressAllDiagnostics(true);
    // A completed record names further types in its bases, fields and member signatures.
    for (std::size_t index = 0; index < pending.size() && index < 4096; ++index)
    {
        const auto [type, location] = pending[index];
        auto* record = type->getAsCXXRecordDecl();
        if (!record)
        {
            continue;
        }
        // EN: T19-036. A member class of a specialization is instantiated lazily too, as a C++ unit that uses it.
        // ES: T19-036. Una clase miembro de una especializacion tambien se instancia al usarla, como en C++.
        if ((llvm::isa<clang::ClassTemplateSpecializationDecl>(record) || record->getInstantiatedFromMemberClass()) &&
            !record->hasDefinition())
        {
            if (!sema.isCompleteType(location, type))
            {
                continue;
            }
        }
        record = record->getDefinition();
        if (!record || record->isDependentContext() || record->isInvalidDecl())
        {
            continue;
        }
        // EN: T19-036. The public member classes of a specialization can be named from NativeSharp
        //     (`Box<int>.Item`); they are instantiated with it.
        // ES: T19-036. Las clases miembro publicas de una especializacion se pueden nombrar desde NativeSharp
        //     (`Box<int>.Item`); se instancian con ella.
        if (llvm::isa<clang::ClassTemplateSpecializationDecl>(record) || record->getInstantiatedFromMemberClass())
        {
            if (touchedSpecializations)
            {
                touchedSpecializations->push_back(record);
            }
            for (const auto* member : record->decls())
            {
                if (const auto* nested = llvm::dyn_cast<clang::CXXRecordDecl>(member);
                    nested && !nested->isImplicit() && nested->getAccess() == clang::AS_public &&
                    nested->getInstantiatedFromMemberClass() && !nested->isDependentContext())
                {
                    add(context.getCanonicalTagType(nested), location);
                }
                else if (!seed.isNull())
                {
                    if (const auto* nestedAlias = llvm::dyn_cast<clang::TypedefNameDecl>(member);
                        nestedAlias && !nestedAlias->isImplicit() && nestedAlias->getAccess() == clang::AS_public &&
                        !nestedAlias->getDeclContext()->isDependentContext())
                    {
                        add(nestedAlias->getUnderlyingType(), location);
                    }
                    // L-096: Instantiate defaulted 0-argument `operator*()` member templates (such as MSVC STL's
                    //     `std::shared_ptr<T>::operator*()`) so `sp->member` and `*sp` publish `__nsc_cpp_deref`.
                    else if (const auto* memberTemplate = llvm::dyn_cast<clang::FunctionTemplateDecl>(member);
                             memberTemplate && memberTemplate->getAccess() == clang::AS_public &&
                             memberTemplate->getTemplateParameters() &&
                             memberTemplate->getTemplateParameters()->getMinRequiredArguments() == 0)
                    {
                        if (const auto* templated =
                                llvm::dyn_cast_or_null<clang::CXXMethodDecl>(memberTemplate->getTemplatedDecl());
                            templated && templated->getOverloadedOperator() == clang::OO_Star &&
                            !templated->isStatic() && templated->getNumParams() == 0)
                        {
                            clang::sema::TemplateDeductionInfo info(location);
                            clang::FunctionDecl* spec = nullptr;
                            if (sema.DeduceTemplateArguments(const_cast<clang::FunctionTemplateDecl*>(memberTemplate),
                                                             nullptr, {}, spec,
                                                             info) == clang::TemplateDeductionResult::Success &&
                                spec && !spec->isInvalidDecl())
                            {
                                sema.InstantiateFunctionDefinition(location, spec, true);
                            }
                        }
                    }
                }
            }
        }
        for (const auto& base : record->bases())
        {
            add(base.getType(), location);
        }
        for (const auto* field : record->fields())
        {
            add(field->getType(), location);
        }
        for (const auto* method : record->methods())
        {
            if (method->isDependentContext() || method->getDescribedFunctionTemplate())
            {
                continue;
            }
            add(method->getReturnType(), location);
            for (const auto* parameter : method->parameters())
            {
                add(parameter->getType(), location);
            }
        }
    }
    diagnostics.setSuppressAllDiagnostics(suppressed);
}

// T13-006: the C++ builtin types a NativeSharp keyword names. / Los tipos basicos C++ que nombra una palabra clave.
clang::QualType builtinTemplateArgumentType(const clang::ASTContext& context, std::string_view name)
{
    if (name == "bool")
    {
        return context.BoolTy;
    }
    // X2: a string literal's element, deduced as C++'s `const char[N]` decays. / El elemento de un literal.
    if (name == "const char")
    {
        return context.getConstType(context.CharTy);
    }
    if (name == "signed char")
    {
        return context.SignedCharTy;
    }
    if (name == "unsigned char")
    {
        return context.UnsignedCharTy;
    }
    if (name == "char16_t")
    {
        return context.Char16Ty;
    }
    // NS char is UTF-16, Windows wchar_t (as in function interop). / NS char es UTF-16, wchar_t de Windows.
    if (name == "wchar_t")
    {
        return context.WCharTy;
    }
    if (name == "short")
    {
        return context.ShortTy;
    }
    if (name == "unsigned short")
    {
        return context.UnsignedShortTy;
    }
    if (name == "int")
    {
        return context.IntTy;
    }
    if (name == "unsigned int")
    {
        return context.UnsignedIntTy;
    }
    if (name == "long long")
    {
        return context.LongLongTy;
    }
    if (name == "unsigned long long")
    {
        return context.UnsignedLongLongTy;
    }
    if (name == "float")
    {
        return context.FloatTy;
    }
    if (name == "double")
    {
        return context.DoubleTy;
    }
    if (name == "void")
    {
        return context.VoidTy;
    }
    return {};
}

std::string_view describeDeduction(clang::TemplateDeductionResult result)
{
    using R = clang::TemplateDeductionResult;
    switch (result)
    {
    case R::ConstraintsNotSatisfied:
        return "constraints not satisfied";
    case R::InvalidExplicitArguments:
        return "invalid explicit template arguments";
    case R::TooManyArguments:
        return "too many template arguments";
    case R::TooFewArguments:
        return "too few template arguments";
    case R::SubstitutionFailure:
        return "substitution failure";
    case R::Incomplete:
    case R::IncompletePack:
        return "the template arguments cannot all be determined";
    default:
        return "template argument deduction failed";
    }
}

// EN: T13-005. The NativeSharp name of a function template specialization: the template name followed by a
//     hash of the qualified template name and the arguments, so overloaded templates share it and NativeSharp
//     overload resolution chooses among their specializations by the call arguments.
// ES: T13-005. El nombre NativeSharp de una especializacion de plantilla de funcion: el nombre de la plantilla
//     seguido de un hash del nombre calificado y de los argumentos, asi lo comparten las plantillas
//     sobrecargadas y la resolucion de sobrecarga de NativeSharp elige entre sus especializaciones por los
//     argumentos de la llamada.
std::string cppFunctionSpecializationName(std::string_view templateName, std::string_view key)
{
    std::uint64_t hash = 1469598103934665603ULL;
    for (const unsigned char c : key)
    {
        hash ^= c;
        hash *= 1099511628211ULL;
    }
    static constexpr char digits[] = "0123456789abcdef";
    std::string name(templateName);
    name += "__f";
    for (int shift = 60; shift >= 0; shift -= 4)
    {
        name.push_back(digits[(hash >> shift) & 0xF]);
    }
    return name;
}

std::string utf8(const std::filesystem::path& path)
{
    const auto value = path.u8string();
    return {reinterpret_cast<const char*>(value.data()), value.size()};
}

std::filesystem::path pathFromUtf8(const char* text)
{
    const std::string_view bytes(text);
    return std::filesystem::path(std::u8string(reinterpret_cast<const char8_t*>(bytes.data()), bytes.size()));
}

// EN: T10-010. A default argument is kept only when Clang reduces it to a constant of the parameter's own
//     kind: an integer, a bool, a real floating value or a null pointer. Enumerations, records and any
//     other value stay Unevaluated, so NativeSharp keeps requiring that argument.
// ES: T10-010. Un argumento predeterminado se conserva solo si Clang lo reduce a una constante del tipo del
//     parametro: entero, bool, flotante real o puntero nulo. Enums, records y cualquier otro valor quedan
//     sin evaluar, asi que NativeSharp sigue exigiendo ese argumento.
// X2-05: a record value that C++ copies and destroys with code (not as bytes). / Un valor record que C++ copia y
//     destruye con codigo (no como bytes).
bool cppNonTrivialRecordValue(clang::QualType type)
{
    const auto* record = type.isNull() ? nullptr : type->getAsCXXRecordDecl();
    return record && record->hasDefinition() && (!record->isTriviallyCopyable() || record->hasNonTrivialDestructor());
}

// A trivially copyable result may still have a non-trivial selected assignment.
// Construct it in the destination rather than treating all of its value operations
// as bytewise; assignment remains subject to ordinary C++ interop resolution.
bool cppReturnNeedsInPlaceConstruction(clang::QualType type)
{
    const auto* record = type.isNull() ? nullptr : type->getAsCXXRecordDecl();
    if (!record || !record->hasDefinition())
    {
        return false;
    }
    if (cppNonTrivialRecordValue(type) || record->hasNonTrivialCopyAssignment())
    {
        return true;
    }
    // An assignment function template can win overload resolution even if the
    // record's implicit copy-assignment special member is trivial or deleted.
    for (const auto* declaration : record->getDefinition()->decls())
    {
        if (const auto* function = llvm::dyn_cast<clang::FunctionTemplateDecl>(declaration))
        {
            if (const auto* method = llvm::dyn_cast<clang::CXXMethodDecl>(function->getTemplatedDecl()))
            {
                if (method->isOverloadedOperator() && method->getOverloadedOperator() == clang::OO_Equal)
                {
                    return true;
                }
            }
        }
    }
    return false;
}

// VT1: whether a field or a base of the record, at any depth, has a volatile-qualified type.
bool cppRecordHasVolatileSubobject(const clang::CXXRecordDecl& record, unsigned depth = 0)
{
    if (depth > 64)
    {
        return true;
    }
    const auto* definition = record.getDefinition();
    if (definition == nullptr)
    {
        return false;
    }
    for (const auto* field : definition->fields())
    {
        const clang::QualType type = field->getASTContext().getBaseElementType(field->getType());
        if (field->getType().isVolatileQualified() || type.isVolatileQualified())
        {
            return true;
        }
        if (const auto* nested = type->getAsCXXRecordDecl();
            nested != nullptr && cppRecordHasVolatileSubobject(*nested, depth + 1))
        {
            return true;
        }
    }
    for (const auto& base : definition->bases())
    {
        if (const auto* nested = base.getType()->getAsCXXRecordDecl();
            nested != nullptr && cppRecordHasVolatileSubobject(*nested, depth + 1))
        {
            return true;
        }
    }
    return false;
}

// X2-05: the reference a by-value adapter takes: `const T&` for a copyable record, `T&&` for a move-only one.
//     / La referencia que toma el adaptador: `const T&` si el record se copia, `T&&` si solo se mueve.
clang::QualType cppByValueAdapterType(clang::ASTContext& context, clang::QualType type)
{
    const auto* record = type->getAsCXXRecordDecl();
    bool copyable = record->needsImplicitCopyConstructor() && !record->defaultedCopyConstructorIsDeleted();
    for (const auto* constructor : record->ctors())
    {
        if (constructor->isCopyConstructor() && !constructor->isDeleted())
        {
            copyable = true;
        }
    }
    const auto value = type.getUnqualifiedType();
    return copyable ? context.getLValueReferenceType(value.withConst()) : context.getRValueReferenceType(value);
}

void captureDefaultArgument(const clang::ParmVarDecl& parameter, clang::ASTContext& context,
                            CppFunctionParameter& captured)
{
    if (!parameter.hasDefaultArg())
    {
        return;
    }
    captured.defaultArgumentKind = CppDefaultArgumentKind::Unevaluated;
    if (parameter.hasUnparsedDefaultArg() || parameter.hasUninstantiatedDefaultArg())
    {
        return;
    }
    const clang::Expr* expression = parameter.getDefaultArg();
    const clang::QualType type = parameter.getType().getCanonicalType();
    clang::Expr::EvalResult result;
    if (!expression || expression->isValueDependent() || expression->isTypeDependent() ||
        !expression->EvaluateAsRValue(result, context) || result.HasSideEffects)
    {
        return;
    }
    if (type->isBooleanType() && result.Val.isInt())
    {
        captured.defaultArgumentKind = CppDefaultArgumentKind::Boolean;
        captured.defaultArgumentBits = result.Val.getInt().getBoolValue() ? 1 : 0;
    }
    else if (type->isIntegerType() && !type->isEnumeralType() && result.Val.isInt() &&
             result.Val.getInt().getBitWidth() <= 64)
    {
        const bool isSigned = type->isSignedIntegerType();
        captured.defaultArgumentKind = isSigned ? CppDefaultArgumentKind::Signed : CppDefaultArgumentKind::Unsigned;
        captured.defaultArgumentBits = isSigned ? static_cast<std::uint64_t>(result.Val.getInt().getSExtValue())
                                                : result.Val.getInt().getZExtValue();
    }
    else if (type->isRealFloatingType() && result.Val.isFloat())
    {
        llvm::APFloat value = result.Val.getFloat();
        bool lost = false;
        value.convert(llvm::APFloat::IEEEdouble(), llvm::APFloat::rmNearestTiesToEven, &lost);
        if (lost || !value.isFinite())
        {
            return;
        }
        captured.defaultArgumentKind = CppDefaultArgumentKind::Floating;
        captured.defaultArgumentBits = value.bitcastToAPInt().getZExtValue();
    }
    else if (type->isPointerType() && result.Val.isLValue() && result.Val.isNullPointer())
    {
        captured.defaultArgumentKind = CppDefaultArgumentKind::NullPointer;
    }
}

// EN: T19-006. The first parameter with a default argument when some default argument is not a constant that
//     NativeSharp writes (T10-010): an enumerator, a record, a global, a call. The function is then called through
//     one Clang adapter per number of written arguments (cppDefaultArgumentThunkSymbol), so Clang evaluates the
//     omitted ones at each call, as in C++.
// ES: T19-006. El primer parametro con argumento predeterminado cuando alguno no es una constante que escribe
//     NativeSharp (T10-010): un enumerador, un record, una global, una llamada. La funcion se llama entonces por un
//     adaptador de Clang por cada numero de argumentos escritos, para que Clang evalue los omitidos en cada
//     llamada, como en C++.
std::optional<std::size_t> defaultArgumentThunkStart(const std::vector<CppFunctionParameter>& parameters,
                                                     bool anyDefault = false)
{
    std::optional<std::size_t> first;
    bool unevaluated = false;
    for (std::size_t index = 0; index < parameters.size(); ++index)
    {
        if (!parameters[index].hasDefaultArgument)
        {
            continue;
        }
        if (!first)
        {
            first = index;
        }
        unevaluated = unevaluated || parameters[index].defaultArgumentKind == CppDefaultArgumentKind::Unevaluated;
    }
    return unevaluated || anyDefault ? first : std::nullopt;
}

// T19-006: the canonical type of a function with only its first parameters. / Con solo sus primeros parametros.
std::string truncatedCanonicalFunctionType(const clang::FunctionDecl& function, std::size_t arity,
                                           clang::ASTContext& context)
{
    std::vector<clang::QualType> types;
    for (std::size_t index = 0; index < arity && index < function.getNumParams(); ++index)
    {
        types.push_back(function.getParamDecl(static_cast<unsigned>(index))->getType());
    }
    clang::FunctionProtoType::ExtProtoInfo info;
    if (const auto* prototype = function.getType()->getAs<clang::FunctionProtoType>())
    {
        info = prototype->getExtProtoInfo();
    }
    return context.getFunctionType(function.getReturnType(), types, info).getCanonicalType().getAsString();
}

// T19-006: a parameter that has no default argument any more. / Un parametro que ya no tiene predeterminado.
void clearDefaultArgument(CppFunctionParameter& parameter)
{
    parameter.hasDefaultArgument = false;
    parameter.defaultArgumentKind = CppDefaultArgumentKind::None;
    parameter.defaultArgumentBits = 0;
}

// EN: T10-005. Named C++ records that enclose a declaration, outermost first; empty for C, where a tag
//     declared in a struct belongs to the file scope.
// ES: T10-005. Records C++ con nombre que encierran una declaracion, del mas externo al mas interno; vacio
//     en C, donde una etiqueta declarada en un struct pertenece al ambito del archivo.
std::vector<std::string> enclosingCppRecords(const clang::Decl& declaration, const clang::ASTContext& context)
{
    std::vector<std::string> records;
    if (!context.getLangOpts().CPlusPlus)
    {
        return records;
    }
    for (const clang::DeclContext* current = declaration.getDeclContext(); current; current = current->getParent())
    {
        if (const auto* record = llvm::dyn_cast<clang::RecordDecl>(current))
        {
            records.push_back(record->getNameAsString());
        }
    }
    std::reverse(records.begin(), records.end());
    return records;
}

// EN: T19-001. A pointer to a C variable length array (`double (*)[m]`, the adjusted type of a parameter
//     `double a[n][m]`) as a pointer to the element left after the last variable dimension: the dimensions up to
//     that one are flattened in row-major order, as a NativeSharp VLA `T[n, m]` lays them out, and the constant
//     ones inside it stay (`double (*)[m][3]` becomes `double (*)[3]`). The address is the same; Clang checks
//     no extent at a call either. Qualifiers of the elements and of each pointer stay. A type with no such
//     pointer comes back unchanged.
// ES: T19-001. Un puntero a un arreglo C de longitud variable (`double (*)[m]`, el tipo ajustado de un parametro
//     `double a[n][m]`) como puntero al elemento que queda despues de la ultima dimension variable: las dimensiones
//     hasta esa se aplanan en orden por filas, como dispone un VLA NativeSharp `T[n, m]`, y las constantes de
//     dentro se quedan (`double (*)[m][3]` pasa a `double (*)[3]`). La direccion es la misma; Clang tampoco
//     comprueba extensiones en una llamada. Los calificadores de los elementos y de cada puntero se conservan.
//     Un tipo sin ese puntero vuelve sin cambios.
clang::QualType flattenVariableArrayPointers(clang::QualType type, clang::ASTContext& context, unsigned depth = 0)
{
    if (type.isNull() || depth > 64 || !type->isVariablyModifiedType())
    {
        return type;
    }
    const clang::QualType canonical = type.getCanonicalType();
    const auto* pointer = canonical->getAs<clang::PointerType>();
    if (!pointer)
    {
        return type;
    }
    clang::QualType pointee = pointer->getPointeeType();
    if (pointee->isVariableArrayType() || (pointee->isArrayType() && pointee->isVariablyModifiedType()))
    {
        clang::QualType current = pointee;
        clang::QualType afterVariable = pointee;
        while (const auto* array = context.getAsArrayType(current))
        {
            current = array->getElementType();
            if (llvm::isa<clang::VariableArrayType>(array))
            {
                afterVariable = current;
            }
        }
        pointee = afterVariable;
    }
    pointee = flattenVariableArrayPointers(pointee, context, depth + 1);
    return context.getQualifiedType(context.getPointerType(pointee), canonical.getLocalQualifiers());
}

// EN: T19-040. How a function-like macro uses each parameter: as a value (an ordinary occurrence, also the GNU
//     `, ##__VA_ARGS__`), turned into a string (`#x`) or pasted to another token (`a##b`).
// ES: T19-040. Como usa una macro de funcion cada parametro: como valor (una aparicion ordinaria, tambien el
//     `, ##__VA_ARGS__` de GNU), convertido en cadena (`#x`) o pegado a otro token (`a##b`).
// EN: AB0 I3. The C++ that nsc emits is linked into a NativeSharp artifact, and a NativeSharp DLL does not start
//     the C runtime. A thread-safe local static compiled for MSVC references `_Init_thread_header`,
//     `_Init_thread_footer`, `_Init_thread_abort` and `_Init_thread_epoch`, which only the C runtime startup
//     libraries define, and linking those drags the whole startup in. Code generation turns the guarantee off for
//     its own emission, as `/Zc:threadSafeInit-` does, so a local static of a header
//     (`btTransform::getIdentity()`, `btMatrix3x3::getIdentity()`, `btQuaternion::getIdentity()`) is initialized on
//     first use with no C runtime. Only code generation reads the option, so parsing, the AST, the ODR hashes and
//     every cache identity stay as they were; the value is restored when the emission ends.
// ES: AB0 I3. El C++ que nsc emite se enlaza en un artefacto de NativeSharp, y una DLL de NativeSharp no arranca
//     el runtime de C. Un static local con seguridad de hilos compilado para MSVC referencia
//     `_Init_thread_header`, `_Init_thread_footer`, `_Init_thread_abort` y `_Init_thread_epoch`, que solo definen
//     las bibliotecas de arranque del runtime de C, y enlazarlas arrastra todo el arranque. La generacion de
//     codigo apaga la garantia para su propia emision, como lo hace `/Zc:threadSafeInit-`, asi que un static local
//     de un header (`btTransform::getIdentity()`, `btMatrix3x3::getIdentity()`,
//     `btQuaternion::getIdentity()`) se inicializa al primer uso sin runtime de C. Solo la generacion de codigo
//     lee la opcion, asi que el parseo, el AST, los hashes ODR y las identidades de cache quedan igual; el valor
//     se restaura al terminar la emision.
struct ScopedNonThreadsafeStatics
{
    explicit ScopedNonThreadsafeStatics(const clang::LangOptions& options)
        : options_(const_cast<clang::LangOptions&>(options)), previous_(options.ThreadsafeStatics)
    {
        options_.ThreadsafeStatics = false;
    }

    ScopedNonThreadsafeStatics(const ScopedNonThreadsafeStatics&) = delete;
    ScopedNonThreadsafeStatics& operator=(const ScopedNonThreadsafeStatics&) = delete;

    ~ScopedNonThreadsafeStatics()
    {
        options_.ThreadsafeStatics = previous_;
    }

private:
    clang::LangOptions& options_;
    bool previous_;
};

struct MacroParameterUses
{
    std::vector<bool> value;
    std::vector<bool> stringified;
    std::vector<bool> pasted;
    // EN: Item 5.3. How many times each parameter appears as a value, and whether the body has `?:`, `&&` or `||`,
    //     which may evaluate an occurrence conditionally.
    // ES: Item 5.3. Cuantas veces aparece cada parametro como valor, y si el cuerpo tiene `?:`, `&&` o `||`, que
    //     pueden evaluar una aparicion de forma condicional.
    std::vector<unsigned> valueCount;
    bool conditional = false;
    // EN: Item 5.10. Whether the macro writes the parameter (`x = ...`, `x += ...`, `++x`, `x--`) or takes its
    //     address (`&x`): it needs the caller's place, not a copy.
    // ES: Item 5.10. Si la macro escribe el parametro (`x = ...`, `x += ...`, `++x`, `x--`) o toma su direccion
    //     (`&x`): necesita el lugar del llamador, no una copia.
    std::vector<bool> written;
    // EN: MC4. Whether the macro uses the parameter as a name that is not a value: a member after `.` or `->`, a
    //     name next to `::`, or a type or member designator of a builtin such as `__builtin_offsetof`.
    std::vector<bool> named;
};

// EN: MC2. How the argument written at one position of a nested function-like macro call reaches the parameter of
//     that macro: as a value evaluated `evaluations` times, turned into a string, pasted, or written by the macro.
//     The root body is one value evaluated once.
struct MacroArgumentUse
{
    bool value = true;
    unsigned evaluations = 1;
    bool stringified = false;
    bool pasted = false;
    bool written = false;
    // MC4: the nested macro uses the parameter as a name.
    bool named = false;
};

// MC2: the evaluation counts saturate, as only "none", "once" and "more than once" matter.
unsigned limitedMacroEvaluations(unsigned long long evaluations)
{
    return evaluations > 1000ULL ? 1000U : static_cast<unsigned>(evaluations);
}

// MC2: the index of the `)` that closes the `(` at `open`, or `end` when the group does not close before `end`.
std::size_t macroClosingParenthesis(llvm::ArrayRef<clang::Token> tokens, std::size_t open, std::size_t end)
{
    int depth = 0;
    for (std::size_t index = open; index < end; ++index)
    {
        if (tokens[index].is(clang::tok::l_paren))
        {
            ++depth;
        }
        else if (tokens[index].is(clang::tok::r_paren))
        {
            --depth;
            if (depth == 0)
            {
                return index;
            }
        }
    }
    return end;
}

// MC2: whether the tokens [begin, end) of the body of `info` are one of its parameters, maybe in parentheses.
bool macroArgumentIsParameter(const clang::MacroInfo& info, std::size_t begin, std::size_t end)
{
    const auto tokens = info.tokens();
    while (end > begin + 2 && tokens[begin].is(clang::tok::l_paren) && tokens[end - 1].is(clang::tok::r_paren) &&
           macroClosingParenthesis(tokens, begin, end) == end - 1)
    {
        ++begin;
        --end;
    }
    if (end != begin + 1)
    {
        return false;
    }
    const auto* identifier = tokens[begin].getIdentifierInfo();
    return identifier && info.getParameterNum(identifier) >= 0;
}

// MC2: whether the tokens [begin, end) of the body of `info` name the parameter `parameter`.
bool macroRangeHasParameter(const clang::MacroInfo& info, std::size_t begin, std::size_t end, int parameter)
{
    const auto tokens = info.tokens();
    for (std::size_t index = begin; index < end; ++index)
    {
        const auto* identifier = tokens[index].getIdentifierInfo();
        if (!identifier)
        {
            continue;
        }
        const int found = info.getParameterNum(identifier);
        if (found >= 0 && (parameter < 0 || found == parameter))
        {
            return true;
        }
    }
    return false;
}

// EN: MC2. The function-like macro that the identifier at `index` of the body of `info` calls when the body is
//     rescanned: a defined function-like macro followed by `(`, not the operand of `#` or `##`, and not a macro
//     being expanded (C does not expand a macro inside its own expansion). Null otherwise.
const clang::MacroInfo* nestedFunctionMacro(const clang::MacroInfo& info, clang::Preprocessor& preprocessor,
                                            const std::vector<const clang::MacroInfo*>& expanding, std::size_t index,
                                            std::size_t end)
{
    const auto tokens = info.tokens();
    const auto* identifier = tokens[index].getIdentifierInfo();
    if (!identifier || index + 1 >= end || !tokens[index + 1].is(clang::tok::l_paren))
    {
        return nullptr;
    }
    if (index > 0 && tokens[index - 1].isOneOf(clang::tok::hash, clang::tok::hashhash))
    {
        return nullptr;
    }
    const clang::MacroInfo* nested = preprocessor.getMacroInfo(identifier);
    if (!nested || nested->isBuiltinMacro() || !nested->isFunctionLike())
    {
        return nullptr;
    }
    if (std::find(expanding.begin(), expanding.end(), nested) != expanding.end())
    {
        return nullptr;
    }
    // MC2: a bound on the depth of nested expansions keeps the analysis finite for generated macro towers.
    if (expanding.size() >= 64)
    {
        return nullptr;
    }
    return nested;
}

// EN: MC3. Whether `name` takes an operand that is not evaluated: `sizeof`, `alignof`, `typeof`, `decltype`, the
//     `noexcept` operator, a static assertion and `__builtin_constant_p`. The controlling expression of `_Generic`
//     is handled apart, as only its first operand is not evaluated.
bool unevaluatedOperandName(llvm::StringRef name)
{
    return name == "sizeof" || name == "_Alignof" || name == "alignof" || name == "__alignof" ||
           name == "__alignof__" || name == "typeof" || name == "__typeof" || name == "__typeof__" ||
           name == "typeof_unqual" || name == "__typeof_unqual" || name == "__typeof_unqual__" || name == "decltype" ||
           name == "__decltype" || name == "noexcept" || name == "_Static_assert" || name == "static_assert" ||
           name == "__builtin_constant_p";
}

// EN: MC3. The tokens of a macro body that lie in an operand that is not evaluated: the parenthesized operand of
//     an operator of unevaluatedOperandName (or the single token after `sizeof x`), and the controlling expression
//     of `_Generic`, up to its first comma.
std::vector<bool> macroUnevaluatedTokens(llvm::ArrayRef<clang::Token> tokens)
{
    std::vector<bool> unevaluated(tokens.size(), false);
    for (std::size_t index = 0; index + 1 < tokens.size(); ++index)
    {
        const auto* identifier = tokens[index].getIdentifierInfo();
        if (!identifier)
        {
            continue;
        }
        const auto name = identifier->getName();
        const bool generic = name == "_Generic";
        if (!generic && !unevaluatedOperandName(name))
        {
            continue;
        }
        if (!tokens[index + 1].is(clang::tok::l_paren))
        {
            // `sizeof x`: the operand is the next token.
            if (!generic)
            {
                unevaluated[index + 1] = true;
            }
            continue;
        }
        int depth = 0;
        for (std::size_t at = index + 1; at < tokens.size(); ++at)
        {
            if (tokens[at].isOneOf(clang::tok::l_paren, clang::tok::l_square, clang::tok::l_brace))
            {
                ++depth;
            }
            else if (tokens[at].isOneOf(clang::tok::r_paren, clang::tok::r_square, clang::tok::r_brace))
            {
                --depth;
            }
            if (depth <= 0)
            {
                break;
            }
            if (generic && depth == 1 && tokens[at].is(clang::tok::comma))
            {
                break;
            }
            unevaluated[at] = true;
        }
    }
    return unevaluated;
}

// EN: MC4. The first argument of the builtin `name` that is a type or a member designator and not a value: every
//     argument of `__builtin_offsetof` and `__builtin_types_compatible_p`, and the second argument of
//     `__builtin_va_arg` and `__builtin_convertvector`. -1 for any other name.
int firstNamedBuiltinArgument(llvm::StringRef name)
{
    if (name == "__builtin_offsetof" || name == "__builtin_types_compatible_p")
    {
        return 0;
    }
    if (name == "__builtin_va_arg" || name == "__builtin_convertvector")
    {
        return 1;
    }
    return -1;
}

// EN: MC4. The tokens of a macro body that lie in an argument of a builtin that firstNamedBuiltinArgument
//     describes as a type or a member designator.
std::vector<bool> macroNamedTokens(llvm::ArrayRef<clang::Token> tokens)
{
    std::vector<bool> named(tokens.size(), false);
    for (std::size_t index = 0; index + 1 < tokens.size(); ++index)
    {
        const auto* identifier = tokens[index].getIdentifierInfo();
        if (!identifier || !tokens[index + 1].is(clang::tok::l_paren))
        {
            continue;
        }
        const int first = firstNamedBuiltinArgument(identifier->getName());
        if (first < 0)
        {
            continue;
        }
        int depth = 0;
        int argument = 0;
        for (std::size_t at = index + 1; at < tokens.size(); ++at)
        {
            if (tokens[at].isOneOf(clang::tok::l_paren, clang::tok::l_square, clang::tok::l_brace))
            {
                ++depth;
            }
            else if (tokens[at].isOneOf(clang::tok::r_paren, clang::tok::r_square, clang::tok::r_brace))
            {
                --depth;
            }
            if (depth <= 0)
            {
                break;
            }
            if (depth == 1 && tokens[at].is(clang::tok::comma))
            {
                ++argument;
                continue;
            }
            if (argument >= first)
            {
                named[at] = true;
            }
        }
    }
    return named;
}

// MC4: whether the occurrence at `index` is a member after `.` or `->`, or a name next to `::`.
bool macroParameterIsMemberName(llvm::ArrayRef<clang::Token> tokens, std::size_t index)
{
    if (index > 0 && tokens[index - 1].isOneOf(clang::tok::period, clang::tok::arrow, clang::tok::coloncolon))
    {
        return true;
    }
    return index + 1 < tokens.size() && tokens[index + 1].is(clang::tok::coloncolon);
}

using MacroParameterUsesCache = std::map<const clang::MacroInfo*, MacroParameterUses>;

MacroParameterUses macroParameterUsesExpanding(const clang::MacroInfo& info, clang::Preprocessor& preprocessor,
                                               std::vector<const clang::MacroInfo*>& expanding,
                                               MacroParameterUsesCache& cache);

void collectMacroParameterUses(const clang::MacroInfo& info, clang::Preprocessor& preprocessor,
                               std::vector<const clang::MacroInfo*>& expanding, MacroParameterUsesCache& cache,
                               const std::vector<bool>& unevaluated, const std::vector<bool>& names, std::size_t begin,
                               std::size_t end, const MacroArgumentUse& context, MacroParameterUses& uses);

// EN: MC2. The use of the argument at position `argument` of a call to `nested`, whose parameter uses are `inner`.
//     When the argument holds the variable arguments of the calling macro, they spread over this and every later
//     parameter of `nested`, so their uses are combined.
MacroArgumentUse nestedMacroArgumentUse(const clang::MacroInfo& info, const clang::MacroInfo& nested,
                                        const MacroParameterUses& inner, unsigned argument, std::size_t begin,
                                        std::size_t end, const MacroArgumentUse& context, bool& conditional)
{
    MacroArgumentUse use = context;
    const unsigned parameters = nested.getNumParams();
    unsigned first = argument;
    if (nested.isVariadic() && parameters > 0 && first >= parameters - 1)
    {
        first = parameters - 1;
    }
    if (first >= parameters)
    {
        return use;
    }
    unsigned last = first;
    if (info.isVariadic() && info.getNumParams() > 0 &&
        macroRangeHasParameter(info, begin, end, static_cast<int>(info.getNumParams() - 1)))
    {
        last = parameters - 1;
    }
    use.value = false;
    use.evaluations = 0;
    use.written = false;
    for (unsigned parameter = first; parameter <= last; ++parameter)
    {
        use.value = use.value || inner.value[parameter];
        use.evaluations =
            std::max(use.evaluations, limitedMacroEvaluations(static_cast<unsigned long long>(context.evaluations) *
                                                              inner.valueCount[parameter]));
        use.stringified = use.stringified || inner.stringified[parameter];
        use.pasted = use.pasted || inner.pasted[parameter];
        use.written = use.written || inner.written[parameter];
        use.named = use.named || inner.named[parameter];
        if (inner.conditional && inner.valueCount[parameter] > 0 && macroRangeHasParameter(info, begin, end, -1))
        {
            conditional = true;
        }
    }
    use.written = use.written && macroArgumentIsParameter(info, begin, end);
    return use;
}

// EN: MC2. The arguments of the call to `nested` written between `open` and `close` in the body of `info`. C
//     expands the call when it rescans the body, so each argument is used as `nested` uses its parameter.
void collectNestedMacroCall(const clang::MacroInfo& info, clang::Preprocessor& preprocessor,
                            std::vector<const clang::MacroInfo*>& expanding, MacroParameterUsesCache& cache,
                            const std::vector<bool>& unevaluated, const std::vector<bool>& names,
                            const clang::MacroInfo& nested, std::size_t open, std::size_t close,
                            const MacroArgumentUse& context, MacroParameterUses& uses)
{
    const auto tokens = info.tokens();
    expanding.push_back(&nested);
    const auto inner = macroParameterUsesExpanding(nested, preprocessor, expanding, cache);
    expanding.pop_back();
    std::size_t argumentBegin = open + 1;
    unsigned argument = 0;
    int depth = 0;
    for (std::size_t at = open + 1; at <= close; ++at)
    {
        if (at < close)
        {
            if (tokens[at].is(clang::tok::l_paren))
            {
                ++depth;
            }
            else if (tokens[at].is(clang::tok::r_paren))
            {
                --depth;
            }
            if (depth != 0 || !tokens[at].is(clang::tok::comma))
            {
                continue;
            }
        }
        const auto use =
            nestedMacroArgumentUse(info, nested, inner, argument, argumentBegin, at, context, uses.conditional);
        collectMacroParameterUses(info, preprocessor, expanding, cache, unevaluated, names, argumentBegin, at, use,
                                  uses);
        argumentBegin = at + 1;
        ++argument;
    }
}

void collectMacroParameterUses(const clang::MacroInfo& info, clang::Preprocessor& preprocessor,
                               std::vector<const clang::MacroInfo*>& expanding, MacroParameterUsesCache& cache,
                               const std::vector<bool>& unevaluated, const std::vector<bool>& names, std::size_t begin,
                               std::size_t end, const MacroArgumentUse& context, MacroParameterUses& uses)
{
    // MC2: an argument the nested macro drops is not used at all.
    if (!context.value && !context.stringified && !context.pasted && !context.named)
    {
        return;
    }
    const unsigned count = info.getNumParams();
    const auto tokens = info.tokens();
    for (std::size_t index = begin; index < end; ++index)
    {
        if (tokens[index].isOneOf(clang::tok::question, clang::tok::ampamp, clang::tok::pipepipe))
        {
            uses.conditional = true;
        }
        const auto* identifier = tokens[index].getIdentifierInfo();
        const int parameter = identifier ? info.getParameterNum(identifier) : -1;
        if (parameter < 0)
        {
            // EN: MC2. A function-like macro that the body calls is expanded with the body. An argument that is
            //     only turned into a string or pasted is not expanded, so its calls stay plain tokens.
            if (!identifier || !context.value)
            {
                continue;
            }
            const auto* nested = nestedFunctionMacro(info, preprocessor, expanding, index, end);
            if (!nested)
            {
                continue;
            }
            const std::size_t close = macroClosingParenthesis(tokens, index + 1, end);
            if (close == end)
            {
                continue;
            }
            collectNestedMacroCall(info, preprocessor, expanding, cache, unevaluated, names, *nested, index + 1, close,
                                   context, uses);
            index = close;
            continue;
        }
        const bool hashBefore = index > 0 && tokens[index - 1].is(clang::tok::hash);
        const bool pasteBefore = index > 0 && tokens[index - 1].is(clang::tok::hashhash);
        const bool pasteAfter = index + 1 < tokens.size() && tokens[index + 1].is(clang::tok::hashhash);
        const bool elision = pasteBefore && info.isVariadic() && static_cast<unsigned>(parameter) + 1 == count &&
                             index > 1 && tokens[index - 2].is(clang::tok::comma);
        if (hashBefore)
        {
            uses.stringified[parameter] = true;
            continue;
        }
        if ((pasteBefore && !elision) || pasteAfter)
        {
            uses.pasted[parameter] = true;
            continue;
        }
        // MC2: the uses a nested macro gives the argument that holds this occurrence.
        if (context.stringified)
        {
            uses.stringified[parameter] = true;
        }
        if (context.pasted)
        {
            uses.pasted[parameter] = true;
        }
        // EN: MC4. A member after `.` or `->`, a name next to `::`, or a type or designator of a builtin is passed
        //     as written: the argument names something in the header and is not a NativeSharp value.
        const bool directName = names[index] || macroParameterIsMemberName(tokens, index);
        if (context.named || directName)
        {
            uses.named[parameter] = true;
        }
        if (directName)
        {
            continue;
        }
        if (!context.value)
        {
            continue;
        }
        uses.value[parameter] = true;
        // MC3: an occurrence in an operand that is not evaluated is neither an evaluation nor a write.
        if (unevaluated[index])
        {
            continue;
        }
        uses.valueCount[parameter] =
            limitedMacroEvaluations(static_cast<unsigned long long>(uses.valueCount[parameter]) + context.evaluations);
        if (context.written)
        {
            uses.written[parameter] = true;
            continue;
        }
        // The parameter may be wrapped in parentheses: `(x) = 0`. / El parametro puede ir entre parentesis.
        // MC2: the parentheses of a call (`f(x)`, also a nested macro) are not grouping parentheses.
        std::size_t after = index + 1;
        std::size_t before = index;
        while (after < tokens.size() && before > 0 && tokens[after].is(clang::tok::r_paren) &&
               tokens[before - 1].is(clang::tok::l_paren) &&
               (before < 2 ||
                !tokens[before - 2].isOneOf(clang::tok::identifier, clang::tok::r_paren, clang::tok::r_square)))
        {
            ++after;
            --before;
        }
        const bool assignedAfter =
            after < tokens.size() &&
            tokens[after].isOneOf(clang::tok::equal, clang::tok::plusequal, clang::tok::minusequal,
                                  clang::tok::starequal, clang::tok::slashequal, clang::tok::percentequal,
                                  clang::tok::ampequal, clang::tok::pipeequal, clang::tok::caretequal,
                                  clang::tok::lesslessequal, clang::tok::greatergreaterequal, clang::tok::plusplus,
                                  clang::tok::minusminus);
        const bool modifiedBefore =
            before > 0 && tokens[before - 1].isOneOf(clang::tok::plusplus, clang::tok::minusminus, clang::tok::amp) &&
            (before < 2 ||
             !tokens[before - 2].isOneOf(clang::tok::identifier, clang::tok::r_paren, clang::tok::numeric_constant));
        // EN: `*(p) = 5` writes through the pointer, not the parameter: a unary `*` before it is a dereference.
        // ES: `*(p) = 5` escribe a traves del puntero, no en el parametro: un `*` unario antes es una
        //     desreferencia.
        const bool dereferenced =
            before > 0 && tokens[before - 1].is(clang::tok::star) &&
            (before < 2 ||
             !tokens[before - 2].isOneOf(clang::tok::identifier, clang::tok::r_paren, clang::tok::numeric_constant));
        if ((assignedAfter && !dereferenced) || modifiedBefore)
        {
            uses.written[parameter] = true;
        }
    }
}

MacroParameterUses macroParameterUsesExpanding(const clang::MacroInfo& info, clang::Preprocessor& preprocessor,
                                               std::vector<const clang::MacroInfo*>& expanding,
                                               MacroParameterUsesCache& cache)
{
    if (const auto found = cache.find(&info); found != cache.end())
    {
        return found->second;
    }
    MacroParameterUses uses;
    const unsigned count = info.getNumParams();
    uses.value.assign(count, false);
    uses.stringified.assign(count, false);
    uses.pasted.assign(count, false);
    uses.valueCount.assign(count, 0);
    uses.written.assign(count, false);
    uses.named.assign(count, false);
    const auto unevaluated = macroUnevaluatedTokens(info.tokens());
    const auto names = macroNamedTokens(info.tokens());
    collectMacroParameterUses(info, preprocessor, expanding, cache, unevaluated, names, 0, info.getNumTokens(),
                              MacroArgumentUse{}, uses);
    cache.emplace(&info, uses);
    return uses;
}

// EN: MC2. The parameter uses of a function-like macro, following the function-like macros its body calls as C
//     expands them: an argument that a nested macro evaluates twice is evaluated twice, one it turns into a string
//     or pastes is used as written, one it writes is written, and one it drops is not used.
MacroParameterUses macroParameterUses(const clang::MacroInfo& info, clang::Preprocessor& preprocessor)
{
    std::vector<const clang::MacroInfo*> expanding{&info};
    MacroParameterUsesCache cache;
    return macroParameterUsesExpanding(info, preprocessor, expanding, cache);
}

// EN: T19-040. The named parameters NativeSharp passes as tokens: those the macro never uses as a value.
// ES: T19-040. Los parametros con nombre que NativeSharp pasa como tokens: los que la macro nunca usa como valor.
std::vector<unsigned> macroTokenParameters(const clang::MacroInfo& info, clang::Preprocessor& preprocessor)
{
    const auto uses = macroParameterUses(info, preprocessor);
    std::vector<unsigned> result;
    const unsigned named = info.isVariadic() ? info.getNumParams() - 1 : info.getNumParams();
    for (unsigned parameter = 0; parameter < named; ++parameter)
    {
        if (!uses.value[parameter])
        {
            result.push_back(parameter);
        }
    }
    // C2-06: variable arguments used only with `#` or `##`. / Argumentos variables usados solo con `#` o `##`.
    // MC4: also variable arguments used only as names.
    if (info.isVariadic() && !uses.value.back() && (uses.stringified.back() || uses.pasted.back() || uses.named.back()))
    {
        result.push_back(kCppVariadicTokenParameters + named);
    }
    return result;
}

// EN: T19-040. A C string literal whose content is `text`, as `#` writes the spelling of an argument.
// ES: T19-040. Un literal de cadena C cuyo contenido es `text`, como `#` escribe la ortografia de un argumento.
std::string cStringLiteral(std::string_view text)
{
    std::string result = "\"";
    for (const char c : text)
    {
        if (c == '\\' || c == '"')
        {
            result.push_back('\\');
        }
        result.push_back(c);
    }
    return result + "\"";
}

// EN: T19-001. The name of the synthetic C struct that carries `_Complex T`: `__complex_` and the spelling of T
//     with `_` for each space (`__complex_double`, `__complex_unsigned_long_long`). Empty for an element that is
//     not a standard integer or real floating type.
// ES: T19-001. El nombre del struct C sintetico que lleva `_Complex T`: `__complex_` y la ortografia de T con `_`
//     por cada espacio (`__complex_double`, `__complex_unsigned_long_long`). Vacio para un elemento que no es un
//     tipo entero o flotante real estandar.
std::string complexCarrierName(clang::QualType element)
{
    const auto* builtin = element.getCanonicalType()->getAs<clang::BuiltinType>();
    if (!builtin)
    {
        return {};
    }
    switch (builtin->getKind())
    {
    case clang::BuiltinType::Char_S:
    case clang::BuiltinType::Char_U:
        return "__complex_char";
    case clang::BuiltinType::SChar:
        return "__complex_signed_char";
    case clang::BuiltinType::UChar:
        return "__complex_unsigned_char";
    case clang::BuiltinType::Short:
        return "__complex_short";
    case clang::BuiltinType::UShort:
        return "__complex_unsigned_short";
    case clang::BuiltinType::Int:
        return "__complex_int";
    case clang::BuiltinType::UInt:
        return "__complex_unsigned_int";
    case clang::BuiltinType::Long:
        return "__complex_long";
    case clang::BuiltinType::ULong:
        return "__complex_unsigned_long";
    case clang::BuiltinType::LongLong:
        return "__complex_long_long";
    case clang::BuiltinType::ULongLong:
        return "__complex_unsigned_long_long";
    case clang::BuiltinType::Float:
        return "__complex_float";
    case clang::BuiltinType::Double:
        return "__complex_double";
    case clang::BuiltinType::LongDouble:
        return "__complex_long_double";
    default:
        return {};
    }
}

// EN: T19-001. The synthetic C struct that carries `_Complex T` in this C translation unit, or null: the struct
//     with the name of complexCarrierName and exactly the fields `real` and `imag` of type T, the one that
//     synthesizeComplexCarriers declares.
// ES: T19-001. El struct C sintetico que lleva `_Complex T` en esta unidad C, o nulo: el struct con el nombre de
//     complexCarrierName y exactamente los campos `real` e `imag` de tipo T, el que declara
//     synthesizeComplexCarriers.
const clang::RecordDecl* complexCarrierRecord(clang::ASTContext& context, clang::QualType element)
{
    const std::string name = complexCarrierName(element);
    if (name.empty())
    {
        return nullptr;
    }
    const clang::QualType expected = element.getCanonicalType().getUnqualifiedType();
    const auto found = context.getTranslationUnitDecl()->lookup(&context.Idents.get(name));
    for (const auto* declaration : found)
    {
        const auto* record = llvm::dyn_cast<clang::RecordDecl>(declaration);
        if (!record || !record->isStruct() || !record->isCompleteDefinition())
        {
            continue;
        }
        std::vector<const clang::FieldDecl*> fields(record->field_begin(), record->field_end());
        if (fields.size() == 2 && fields[0]->getName() == "real" && fields[1]->getName() == "imag" &&
            !fields[0]->isBitField() && !fields[1]->isBitField() &&
            fields[0]->getType().getCanonicalType() == expected && fields[1]->getType().getCanonicalType() == expected)
        {
            // EN: Item 3.13. The name and fields are not enough: the carrier must have the size and alignment of
            //     `_Complex T` (a `#pragma pack` or an attribute in the header could change them).
            // ES: Item 3.13. El nombre y los campos no bastan: el portador debe tener el tamano y la alineacion de
            //     `_Complex T` (un `#pragma pack` o un atributo del encabezado podria cambiarlos).
            const clang::QualType complex = context.getComplexType(expected);
            const clang::QualType carrier = context.getCanonicalTagType(record);
            if (context.getTypeSize(carrier) != context.getTypeSize(complex) ||
                context.getTypeAlign(carrier) != context.getTypeAlign(complex))
            {
                continue;
            }
            return record;
        }
    }
    return nullptr;
}

// EN: L-018. Clang spells an unnamed record as `(anonymous union at <file>:<line>:<column>)` with the file as the
//     #include reached it, so the same union of one header is `glm\.\ext\..\detail\type_vec4.hpp` in one session and
//     `glm\gtc\..\.\ext\..\detail\type_vec4.hpp` in another, and the sessions disagree on one record. The file part is
//     normalized lexically (`.` and `..` removed), which names the same file in every session.
// ES: L-018. Clang escribe un record sin nombre como `(anonymous union at <archivo>:<linea>:<columna>)` con el
//     archivo como lo alcanzo el #include, asi que la misma union de un encabezado es `glm\.\ext\..\detail\...` en
//     una sesion y `glm\gtc\..\.\ext\..\detail\...` en otra, y las sesiones discrepan sobre un record. La parte de
//     archivo se normaliza lexicamente (se quitan `.` y `..`), lo que nombra el mismo archivo en toda sesion.
std::string normalizeUnnamedLocations(std::string spelling)
{
    if (spelling.find(" at ") == std::string::npos)
    {
        return spelling;
    }
    std::string result;
    result.reserve(spelling.size());
    std::size_t cursor = 0;
    while (cursor < spelling.size())
    {
        const auto open = spelling.find('(', cursor);
        if (open == std::string::npos)
        {
            break;
        }
        const std::string_view rest(spelling.data() + open, spelling.size() - open);
        const bool unnamed =
            rest.starts_with("(anonymous") || rest.starts_with("(unnamed") || rest.starts_with("(lambda");
        const auto at = unnamed ? spelling.find(" at ", open) : std::string::npos;
        const auto close = at == std::string::npos ? std::string::npos : spelling.find(')', at);
        // The location ends with `:<line>:<column>`; the file is what precedes those two numbers.
        const auto column = close == std::string::npos ? std::string::npos : spelling.rfind(':', close);
        const auto line =
            column == std::string::npos || column <= at ? std::string::npos : spelling.rfind(':', column - 1);
        if (line == std::string::npos || line <= at + 4)
        {
            result.append(spelling, cursor, open + 1 - cursor);
            cursor = open + 1;
            continue;
        }
        result.append(spelling, cursor, at + 4 - cursor);
        const std::string file = spelling.substr(at + 4, line - (at + 4));
        result += std::filesystem::path(file).lexically_normal().string();
        cursor = line;
    }
    result.append(spelling, cursor, std::string::npos);
    return result;
}

// EN: WC1. Whether `type` is `wchar_t`: the C++ builtin type, or in C (which has no builtin wide character type)
//     the `wchar_t` typedef that the C library declares, reached through any chain of typedefs (`WCHAR`).
bool namesWideCharacter(clang::QualType type)
{
    for (unsigned depth = 0; !type.isNull() && depth < 64; ++depth)
    {
        if (type->isSpecificBuiltinType(clang::BuiltinType::WChar_S) ||
            type->isSpecificBuiltinType(clang::BuiltinType::WChar_U))
        {
            return true;
        }
        const auto* alias = type->getAs<clang::TypedefType>();
        if (alias == nullptr)
        {
            return false;
        }
        if (alias->getDecl()->getName() == "wchar_t")
        {
            return true;
        }
        type = alias->getDecl()->getUnderlyingType();
    }
    return false;
}

CppType describeType(clang::QualType type, clang::ASTContext& context, unsigned depth = 0)
{
    CppType result;
    if (type.isNull())
    {
        return result;
    }
    // T19-001: the carrier of a pointer to a C variable length array. / El portador de un puntero a un arreglo C de
    //     longitud variable.
    if (const auto flattened = flattenVariableArrayPointers(type, context); flattened != type)
    {
        result = describeType(flattened, context, depth);
        result.spelling = type.getAsString();
        return result;
    }
    result.spelling = normalizeUnnamedLocations(type.getAsString());
    const clang::QualType canonical = type.getCanonicalType();
    result.canonicalSpelling = normalizeUnnamedLocations(canonical.getAsString());
    result.unqualifiedCanonicalSpelling = normalizeUnnamedLocations(canonical.getUnqualifiedType().getAsString());
    result.isConst = canonical.isConstQualified();
    result.isVolatile = canonical.isVolatileQualified();
    result.isRestrict = canonical.isRestrictQualified();
    result.wideCharacter = namesWideCharacter(type); // WC1
    const clang::Type* raw = canonical.getTypePtr();
    // C3-02: the width of `_BitInt(N)`. / El ancho de `_BitInt(N)`.
    if (const auto* bitInt = raw->getAs<clang::BitIntType>())
    {
        result.bitIntWidth = bitInt->getNumBits();
    }
    // EN: T19-001. A `_Complex T` is described as its synthetic struct `{ T real; T imag; }`, which has the
    //     representation C11 6.2.5p13 gives it and is passed like it in every calling convention of the target.
    //     In C++ (a Clang extension, usually a C header read as C++) the struct is a trivial C++ record.
    // ES: T19-001. Un `_Complex T` se describe como su struct sintetico `{ T real; T imag; }`, que tiene la
    //     representacion que le da C11 6.2.5p13 y se pasa como el en cada convencion de llamada del destino. En C++
    //     (una extension de Clang, por lo comun un encabezado C leido como C++) el struct es un record C++ trivial.
    if (const auto* complex = llvm::dyn_cast<clang::ComplexType>(raw))
    {
        if (const auto* carrier = complexCarrierRecord(context, complex->getElementType()))
        {
            const clang::QualType record =
                context.getQualifiedType(context.getCanonicalTagType(carrier), canonical.getLocalQualifiers());
            CppType described = describeType(record, context, depth);
            described.spelling = result.spelling;
            return described;
        }
    }
    clang::QualType element;
    if (const auto* atomic = llvm::dyn_cast<clang::AtomicType>(raw))
    {
        result.kind = CppTypeKind::Atomic;
        element = atomic->getValueType();
    }
    else if (raw->isVoidType())
    {
        result.kind = CppTypeKind::Void;
    }
    else if (raw->isBooleanType())
    {
        result.kind = CppTypeKind::Boolean;
    }
    else if (const auto* enumType = raw->getAs<clang::EnumType>())
    {
        result.kind = CppTypeKind::Enumeration;
        const auto* declaration = enumType->getDecl();
        if (const auto* definition = declaration->getDefinition())
        {
            declaration = definition;
        }
        // EN: T19-005. In C++ too, `typedef enum { ... } E;` gives the enum the name E for linkage, as Clang
        //     mangles it.
        // ES: T19-005. Tambien en C++, `typedef enum { ... } E;` da al enum el nombre E para el enlace, como lo
        //     decora Clang.
        const auto* anonymousAlias =
            declaration->getName().empty() ? declaration->getTypedefNameForAnonDecl() : nullptr;
        result.enumIdentity = CppEnumTypeIdentity{
            anonymousAlias ? anonymousAlias->getNameAsString() : declaration->getNameAsString(),
            anonymousAlias ? anonymousAlias->getQualifiedNameAsString() : declaration->getQualifiedNameAsString(),
            (declaration->getName().empty() && !anonymousAlias) || declaration->isInAnonymousNamespace(),
            declarationUsr(declaration)};
        result.enumIdentity->containingRecords = enclosingCppRecords(*declaration, context);
        if (depth < 64 && !declaration->getIntegerType().isNull())
        {
            result.enumUnderlying =
                std::make_shared<CppType>(describeType(declaration->getIntegerType(), context, depth + 1));
        }
    }
    else if (raw->isSignedIntegerType())
    {
        result.kind = CppTypeKind::SignedInteger;
    }
    else if (raw->isUnsignedIntegerType())
    {
        result.kind = CppTypeKind::UnsignedInteger;
    }
    else if (raw->isRealFloatingType())
    {
        result.kind = CppTypeKind::Floating;
        result.ieeeBinary64 = result.unqualifiedCanonicalSpelling == "long double" &&
                              &context.getFloatTypeSemantics(canonical) == &llvm::APFloat::IEEEdouble();
    }
    else if (raw->isPointerType())
    {
        result.kind = CppTypeKind::Pointer;
        element = raw->getPointeeType();
    }
    // T14-007: `T C::*` and `R (C::*)(A)` keep no kind. / `T C::*` y `R (C::*)(A)` no tienen tipo.
    else if (raw->isMemberPointerType())
    {
        result.memberPointer = true;
    }
    else if (raw->isLValueReferenceType())
    {
        result.kind = CppTypeKind::LValueReference;
        element = raw->getPointeeType();
    }
    else if (raw->isRValueReferenceType())
    {
        result.kind = CppTypeKind::RValueReference;
        element = raw->getPointeeType();
    }
    else if (const auto* vector = raw->getAs<clang::VectorType>())
    {
        const auto lane = vector->getElementType();
        if (!raw->isSizelessType() && lane->isBuiltinType() &&
            ((lane->isIntegerType() && !lane->isBooleanType()) ||
             lane->isSpecificBuiltinType(clang::BuiltinType::Float) ||
             lane->isSpecificBuiltinType(clang::BuiltinType::Double)) &&
            context.getTypeSize(lane) >= 8 && context.getTypeSize(lane) <= 64)
        {
            result.kind = CppTypeKind::FixedVector;
            result.arrayCount = vector->getNumElements();
            element = lane;
        }
    }
    else if (raw->isArrayType())
    {
        result.kind = CppTypeKind::Array;
        result.isIncompleteArray = context.getAsIncompleteArrayType(canonical) != nullptr;
        if (const auto* array = context.getAsArrayType(canonical))
        {
            element = array->getElementType();
        }
        if (const auto* array = context.getAsConstantArrayType(canonical))
        {
            if (array->getSize().getActiveBits() <= 64)
            {
                result.arrayCount = array->getSize().getZExtValue();
            }
        }
    }
    else if (const auto* recordType = raw->getAs<clang::RecordType>())
    {
        result.kind = CppTypeKind::Record;
        const auto* record = recordType->getDecl()->getCanonicalDecl();
        if (const auto* definition = record->getDefinition())
        {
            record = definition;
        }
        CppRecordTypeIdentity identity;
        identity.clangUsr = declarationUsr(record);
        const auto* specialization = llvm::dyn_cast<clang::ClassTemplateSpecializationDecl>(record);
        const auto specializationName = specialization ? cppSpecializationName(*specialization) : std::nullopt;
        identity.name = specializationName ? *specializationName : record->getNameAsString();
        // EN: AT1. In C++ too, `typedef struct { ... } S;` gives the record the name S for linkage, as Clang
        //     mangles it (matching T19-005 for `typedef enum { ... } E;`).
        // ES: AT1. Tambien en C++, `typedef struct { ... } S;` da al record el nombre S para el enlace, como lo
        //     decora Clang (igual que T19-005 para `typedef enum { ... } E;`).
        if (identity.name.empty())
        {
            if (const auto* alias = record->getTypedefNameForAnonDecl())
            {
                identity.name = alias->getNameAsString();
            }
        }
        identity.anonymousContext = identity.name.empty();
        for (const clang::DeclContext* current = record; current != nullptr; current = current->getParent())
        {
            // T19-036: only a specialization without a NativeSharp name leaves the identity inexact.
            // T19-036: solo una especializacion sin nombre NativeSharp deja la identidad inexacta.
            const auto* enclosingSpecialization = llvm::dyn_cast<clang::ClassTemplateSpecializationDecl>(current);
            identity.specializationContext |=
                enclosingSpecialization &&
                !(current == record ? specializationName.has_value()
                                    : cppSpecializationName(*enclosingSpecialization).has_value());
            if (const auto* ns = llvm::dyn_cast<clang::NamespaceDecl>(current))
            {
                if (ns->isAnonymousNamespace())
                {
                    identity.anonymousContext = true;
                }
                else
                {
                    identity.namespaceSegments.push_back(ns->getNameAsString());
                }
            }
            else if (current != record)
            {
                if (const auto* enclosing = llvm::dyn_cast<clang::RecordDecl>(current))
                {
                    const auto name = cppEnclosingRecordName(*enclosing).value_or(enclosing->getNameAsString());
                    if (name.empty())
                    {
                        identity.anonymousContext = true;
                    }
                    else
                    {
                        identity.containingRecords.push_back(name);
                    }
                }
            }
        }
        std::reverse(identity.namespaceSegments.begin(), identity.namespaceSegments.end());
        std::reverse(identity.containingRecords.begin(), identity.containingRecords.end());
        result.recordIdentity = std::move(identity);
        // C3-06: the members of a transparent union. / Los miembros de una union transparente.
        if (record->isUnion() && record->hasAttr<clang::TransparentUnionAttr>() && depth < 64)
        {
            auto members = std::make_shared<std::vector<CppType>>();
            if (const auto* unionDecl = llvm::dyn_cast<clang::RecordDecl>(record))
            {
                for (const auto* field : unionDecl->fields())
                {
                    members->push_back(describeType(field->getType(), context, depth + 1));
                }
            }
            if (!members->empty())
            {
                result.transparentUnionMembers = std::move(members);
            }
        }
    }
    else if (const auto* function = raw->getAs<clang::FunctionType>())
    {
        result.kind = CppTypeKind::Function;
        if (depth < 64)
        {
            auto signature = std::make_shared<CppFunctionType>();
            signature->returnType = describeType(function->getReturnType(), context, depth + 1);
            signature->callingConvention = clang::FunctionType::getNameForCallConv(function->getCallConv()).str();
            if (const auto* prototype = llvm::dyn_cast<clang::FunctionProtoType>(function))
            {
                signature->hasPrototype = true;
                signature->variadic = prototype->isVariadic();
                for (const auto parameter : prototype->param_types())
                {
                    signature->parameterTypes.push_back(describeType(parameter, context, depth + 1));
                }
            }
            result.function = std::move(signature);
        }
    }

    if (!element.isNull() && depth < 64)
    {
        CppType described = describeType(element, context, depth + 1);
        // WC1: the written pointee keeps the typedefs (`const WCHAR*`) that the canonical one has lost.
        if (result.kind == CppTypeKind::Pointer && !described.wideCharacter)
        {
            described.wideCharacter = namesWideCharacter(type->getPointeeType());
        }
        result.element = std::make_shared<CppType>(std::move(described));
    }
    if (result.kind != CppTypeKind::Unsupported && result.kind != CppTypeKind::Void &&
        result.kind != CppTypeKind::Function && result.kind != CppTypeKind::LValueReference &&
        result.kind != CppTypeKind::RValueReference && !raw->isIncompleteType() && !raw->isDependentType() &&
        !raw->isUndeducedType() && !raw->isSizelessType() &&
        // T19-001: a pointer has its size even when its pointee is variably modified (a callback with a VLA
        //     parameter). / Un puntero tiene su tamano aunque su apuntado sea variablemente modificado.
        (!raw->isVariablyModifiedType() || result.kind == CppTypeKind::Pointer))
    {
        result.sizeBits = context.getTypeSize(canonical);
        result.alignmentBits = context.getTypeAlign(canonical);
    }
    return result;
}

// EN: T19-001. Adds to the types reached from a C type the element of each `_Complex T` it contains, through
//     pointers, arrays, `_Atomic`, function prototypes and the fields of records.
// ES: T19-001. Agrega a los tipos alcanzados desde un tipo C el elemento de cada `_Complex T` que contiene, a traves
//     de punteros, arreglos, `_Atomic`, prototipos de funcion y los campos de records.
void collectComplexElements(clang::QualType type, clang::ASTContext& context, std::set<const clang::Type*>& visited,
                            std::vector<std::pair<clang::QualType, clang::SourceLocation>>& elements,
                            clang::SourceLocation use, unsigned depth = 0)
{
    if (type.isNull() || depth > 64)
    {
        return;
    }
    const clang::QualType canonical = type.getCanonicalType();
    const clang::Type* raw = canonical.getTypePtr();
    if (!visited.insert(raw).second)
    {
        return;
    }
    if (const auto* complex = llvm::dyn_cast<clang::ComplexType>(raw))
    {
        const clang::QualType element = complex->getElementType().getCanonicalType().getUnqualifiedType();
        bool known = false;
        for (const auto& existing : elements)
        {
            known |= existing.first == element;
        }
        if (!known)
        {
            elements.emplace_back(element, use);
        }
        return;
    }
    if (const auto* atomic = llvm::dyn_cast<clang::AtomicType>(raw))
    {
        return collectComplexElements(atomic->getValueType(), context, visited, elements, use, depth + 1);
    }
    if (raw->isPointerType())
    {
        return collectComplexElements(raw->getPointeeType(), context, visited, elements, use, depth + 1);
    }
    if (const auto* array = context.getAsArrayType(canonical))
    {
        return collectComplexElements(array->getElementType(), context, visited, elements, use, depth + 1);
    }
    if (const auto* function = raw->getAs<clang::FunctionType>())
    {
        collectComplexElements(function->getReturnType(), context, visited, elements, use, depth + 1);
        if (const auto* prototype = llvm::dyn_cast<clang::FunctionProtoType>(function))
        {
            for (const auto parameter : prototype->param_types())
            {
                collectComplexElements(parameter, context, visited, elements, use, depth + 1);
            }
        }
        return;
    }
    if (const auto* recordType = raw->getAs<clang::RecordType>())
    {
        const auto* record = recordType->getDecl()->getDefinition();
        if (!record)
        {
            return;
        }
        for (const auto* field : record->fields())
        {
            collectComplexElements(field->getType(), context, visited, elements, use, depth + 1);
        }
    }
}

// EN: T19-001. Declares, in a C translation unit, one synthetic C struct `{ T real; T imag; }` for each `_Complex T`
//     that its functions, variables, typedefs and records use, unless the unit already declares that name. The
//     struct is located at the first declaration that uses the type, so diagnostics and the inventory have a
//     source; the inventory imports it like any other C struct, and the same struct of another header is the same
//     C type by its Clang identity (T08-D09). A complex value takes the paths of a C record by value: parameters,
//     results, fields, globals, pointers, arrays and callbacks. In a C++ unit (`_Complex` is a Clang extension
//     there) the struct is a trivial C++ record, passed like the other trivial C++ records.
// ES: T19-001. Declara, en una unidad C, un struct C sintetico `{ T real; T imag; }` por cada `_Complex T` que usan
//     sus funciones, variables, typedefs y records, salvo que la unidad ya declare ese nombre. El struct se ubica en
//     la primera declaracion que usa el tipo, asi que los diagnosticos y el inventario tienen un origen; el
//     inventario lo importa como cualquier struct C, y el mismo struct de otro encabezado es el mismo tipo C por su
//     identidad de Clang (T08-D09). Un valor complejo sigue los caminos de un record C por valor: parametros,
//     resultados, campos, globales, punteros, arreglos y callbacks. En una unidad C++ (alli `_Complex` es una
//     extension de Clang) el struct es un record C++ trivial, que se pasa como los demas records C++ triviales.
void synthesizeComplexCarriers(clang::ASTContext& context)
{
    std::set<const clang::Type*> visited;
    std::vector<std::pair<clang::QualType, clang::SourceLocation>> elements;
    std::vector<const clang::DeclContext*> pending{context.getTranslationUnitDecl()};
    while (!pending.empty())
    {
        const clang::DeclContext* current = pending.back();
        pending.pop_back();
        for (const clang::Decl* declaration : current->decls())
        {
            if (const auto* linkage = llvm::dyn_cast<clang::LinkageSpecDecl>(declaration))
            {
                pending.push_back(linkage);
            }
            else if (const auto* nested = llvm::dyn_cast<clang::NamespaceDecl>(declaration))
            {
                pending.push_back(nested);
            }
            else if (const auto* value = llvm::dyn_cast<clang::ValueDecl>(declaration))
            {
                collectComplexElements(value->getType(), context, visited, elements, value->getLocation());
            }
            else if (const auto* alias = llvm::dyn_cast<clang::TypedefNameDecl>(declaration))
            {
                collectComplexElements(alias->getUnderlyingType(), context, visited, elements, alias->getLocation());
            }
            else if (const auto* record = llvm::dyn_cast<clang::RecordDecl>(declaration))
            {
                collectComplexElements(context.getCanonicalTagType(record), context, visited, elements,
                                       record->getLocation());
            }
        }
    }
    clang::TranslationUnitDecl* unit = context.getTranslationUnitDecl();
    for (const auto& [element, use] : elements)
    {
        const std::string name = complexCarrierName(element);
        if (name.empty())
        {
            continue;
        }
        auto& identifier = context.Idents.get(name);
        if (!unit->lookup(&identifier).empty())
        {
            continue;
        }
        clang::RecordDecl* record =
            context.getLangOpts().CPlusPlus
                ? clang::CXXRecordDecl::Create(context, clang::TagTypeKind::Struct, unit, use, use, &identifier)
                : clang::RecordDecl::Create(context, clang::TagTypeKind::Struct, unit, use, use, &identifier);
        record->startDefinition();
        for (const char* fieldName : {"real", "imag"})
        {
            auto* field =
                clang::FieldDecl::Create(context, record, use, use, &context.Idents.get(fieldName), element,
                                         context.getTrivialTypeSourceInfo(element), nullptr, false, clang::ICIS_NoInit);
            field->setAccess(clang::AS_public);
            record->addDecl(field);
        }
        record->completeDefinition();
        unit->addDecl(record);
    }
}

std::optional<std::string> cachedFileBufferHash(const clang::SourceManager& source, clang::FileID file,
                                                std::unordered_map<unsigned, std::string>& bufferHashes)
{
    if (file.isInvalid())
    {
        return std::nullopt;
    }
    const auto key = file.getHashValue();
    if (const auto existing = bufferHashes.find(key); existing != bufferHashes.end())
    {
        return existing->second;
    }
    bool invalid = false;
    const auto contents = source.getBufferData(file, &invalid);
    if (invalid)
    {
        return std::nullopt;
    }
    const auto* data = reinterpret_cast<const std::uint8_t*>(contents.data());
    auto hex = basic::sha256Hex(basic::sha256(std::span(data, contents.size())));
    auto [position, inserted] = bufferHashes.emplace(key, std::move(hex));
    return position->second;
}

void collectEnums(const clang::DeclContext& context, clang::ASTContext& astContext,
                  std::set<const clang::EnumDecl*>& seen, std::vector<CppEnumDeclaration>& result,
                  std::unordered_map<unsigned, std::string>& bufferHashes)
{
    for (const clang::Decl* declaration : context.decls())
    {
        if (const auto* nested = llvm::dyn_cast<clang::NamespaceDecl>(declaration))
        {
            collectEnums(*nested, astContext, seen, result, bufferHashes);
            continue;
        }
        if (const auto* linkage = llvm::dyn_cast<clang::LinkageSpecDecl>(declaration))
        {
            collectEnums(*linkage, astContext, seen, result, bufferHashes);
            continue;
        }
        if (!astContext.getLangOpts().CPlusPlus)
        {
            if (const auto* record = llvm::dyn_cast<clang::RecordDecl>(declaration))
            {
                collectEnums(*record, astContext, seen, result, bufferHashes);
                continue;
            }
        }
        // EN: T10-005. A public enum of a named, non-template C++ record definition, at any public depth.
        // ES: T10-005. Un enum publico de una definicion de record C++ con nombre y sin plantilla, a cualquier
        //     profundidad publica.
        if (const auto* record = llvm::dyn_cast<clang::CXXRecordDecl>(declaration))
        {
            if (record->isThisDeclarationADefinition() && !record->isImplicit() && !record->isDependentContext() &&
                !record->getName().empty() && !record->isLambda() && !record->getDescribedClassTemplate() &&
                !llvm::isa<clang::ClassTemplateSpecializationDecl>(record) &&
                (record->getAccess() == clang::AS_none || record->getAccess() == clang::AS_public))
            {
                collectEnums(*record, astContext, seen, result, bufferHashes);
            }
            continue;
        }
        // EN: T19-005. A private or protected enum of such a record is collected with its access, so that
        //     NativeSharp reports the access when a program names it; an unnamed one gives its enumerators to the
        //     record.
        // ES: T19-005. Un enum privado o protegido de ese record se recoge con su acceso, para que NativeSharp
        //     informe el acceso cuando un programa lo nombra; uno sin nombre da sus enumeradores al record.
        const auto* enumeration = llvm::dyn_cast<clang::EnumDecl>(declaration);
        if (!enumeration || enumeration->isImplicit() || enumeration->isDependentContext() ||
            (llvm::isa<clang::CXXRecordDecl>(enumeration->getDeclContext()) &&
             enumeration->getAccess() == clang::AS_none) ||
            !seen.insert(enumeration->getCanonicalDecl()).second)
        {
            continue;
        }
        if (const auto* definition = enumeration->getDefinition())
        {
            enumeration = definition;
        }
        CppEnumDeclaration value;
        value.clangUsr = declarationUsr(enumeration);
        value.isCxx = astContext.getLangOpts().CPlusPlus;
        // T19-005: also in C++. / Tambien en C++.
        const auto* anonymousAlias =
            enumeration->getName().empty() ? enumeration->getTypedefNameForAnonDecl() : nullptr;
        value.name = anonymousAlias ? anonymousAlias->getNameAsString() : enumeration->getNameAsString();
        value.qualifiedName =
            anonymousAlias ? anonymousAlias->getQualifiedNameAsString() : enumeration->getQualifiedNameAsString();
        value.containingRecords = enclosingCppRecords(*enumeration, astContext);
        if (llvm::isa<clang::CXXRecordDecl>(enumeration->getDeclContext()))
        {
            value.access = enumeration->getAccess() == clang::AS_private     ? CppAccess::Private
                           : enumeration->getAccess() == clang::AS_protected ? CppAccess::Protected
                                                                             : CppAccess::Public;
        }
        value.complete = enumeration->isCompleteDefinition();
        value.scoped = enumeration->isScoped();
        const clang::QualType enumType = astContext.getCanonicalTagType(enumeration);
        if (!enumType->isIncompleteType() && !enumType->isDependentType())
        {
            value.sizeBits = astContext.getTypeSize(enumType);
            value.alignmentBits = astContext.getTypeAlign(enumType);
        }
        if (!enumeration->getIntegerType().isNull())
        {
            value.underlyingType = describeType(enumeration->getIntegerType(), astContext);
        }
        const auto location = astContext.getSourceManager().getPresumedLoc(enumeration->getLocation());
        if (location.isValid())
        {
            value.location =
                CppSourcePoint{pathFromUtf8(location.getFilename()), location.getLine(), location.getColumn()};
        }
        const auto physical = enumeration->getLocation();
        if (physical.isFileID())
        {
            const auto& source = astContext.getSourceManager();
            const auto filename = source.getFilename(physical);
            const auto file = source.getFileID(physical);
            if (!filename.empty() && filename.front() != '<')
            {
                if (auto hash = cachedFileBufferHash(source, file, bufferHashes))
                {
                    value.sourceProvenance = CppEnumDeclaration::SourceProvenance{
                        pathFromUtf8(filename.str().c_str()), std::move(*hash), source.getFileOffset(physical)};
                }
            }
        }
        if (value.complete)
        {
            for (const auto* enumerator : enumeration->enumerators())
            {
                const auto integer = enumerator->getInitVal();
                llvm::SmallString<32> digits;
                integer.toString(digits, 10);
                CppEnumeratorDeclaration item;
                item.clangUsr = declarationUsr(enumerator);
                item.name = enumerator->getNameAsString();
                item.decimalValue = std::string(digits.str());
                item.valueBits = integer.getBitWidth();
                item.valueIsUnsigned = integer.isUnsigned();
                item.valueType = describeType(enumerator->getType(), astContext);
                const auto point = astContext.getSourceManager().getPresumedLoc(enumerator->getLocation());
                if (point.isValid())
                {
                    item.location =
                        CppSourcePoint{pathFromUtf8(point.getFilename()), point.getLine(), point.getColumn()};
                }
                value.enumerators.push_back(std::move(item));
            }
        }
        result.push_back(std::move(value));
    }
}

void collectTypeAliases(const clang::DeclContext& context, clang::ASTContext& astContext,
                        std::set<const clang::TypedefNameDecl*>& seen, std::vector<CppTypeAliasDeclaration>& result)
{
    for (const clang::Decl* declaration : context.decls())
    {
        if (const auto* nested = llvm::dyn_cast<clang::NamespaceDecl>(declaration))
        {
            collectTypeAliases(*nested, astContext, seen, result);
            continue;
        }
        if (const auto* linkage = llvm::dyn_cast<clang::LinkageSpecDecl>(declaration))
        {
            collectTypeAliases(*linkage, astContext, seen, result);
            continue;
        }
        // EN: TA2. The public typedefs of a defined, non-template class are named through it, as C++ qualified lookup
        //     does (`btThreadSupportInterface::ThreadFunc`, a function pointer type of the SDK's task support).
        // ES: TA2. Los typedefs publicos de una clase definida y no plantilla se nombran a traves de ella, como la
        //     busqueda calificada de C++.
        if (const auto* record = llvm::dyn_cast<clang::CXXRecordDecl>(declaration))
        {
            if (record->isThisDeclarationADefinition() && !record->isDependentContext() && !record->getName().empty() &&
                !llvm::isa<clang::ClassTemplateSpecializationDecl>(record) && !record->getDescribedClassTemplate())
            {
                collectTypeAliases(*record, astContext, seen, result);
            }
            continue;
        }
        const auto* alias = llvm::dyn_cast<clang::TypedefNameDecl>(declaration);
        if (!alias || alias->isImplicit() || alias->getName().empty() || context.isDependentContext() ||
            (llvm::isa<clang::CXXRecordDecl>(context) && alias->getAccess() != clang::AS_public) ||
            !seen.insert(alias->getCanonicalDecl()).second)
        {
            continue;
        }
        CppTypeAliasDeclaration value;
        value.clangUsr = declarationUsr(alias);
        value.name = alias->getNameAsString();
        value.qualifiedName = alias->getQualifiedNameAsString();
        value.insideAnonymousNamespace = alias->isInAnonymousNamespace();
        value.underlyingType = describeType(alias->getUnderlyingType(), astContext);
        const auto location = astContext.getSourceManager().getPresumedLoc(alias->getLocation());
        if (location.isValid())
        {
            value.location =
                CppSourcePoint{pathFromUtf8(location.getFilename()), location.getLine(), location.getColumn()};
        }
        result.push_back(std::move(value));
    }
}

void collectNamespaces(const clang::DeclContext& context, clang::ASTContext& astContext, bool insideAnonymous,
                       std::set<const clang::NamespaceDecl*>& seen, std::vector<CppNamespaceDeclaration>& result)
{
    for (const clang::Decl* declaration : context.decls())
    {
        const auto* item = llvm::dyn_cast<clang::NamespaceDecl>(declaration);
        if (!item)
        {
            continue;
        }
        const bool anonymous = item->isAnonymousNamespace();
        if (seen.insert(item->getCanonicalDecl()).second)
        {
            CppNamespaceDeclaration value;
            value.clangUsr = declarationUsr(item);
            value.qualifiedName = item->getQualifiedNameAsString();
            value.isInline = item->isInline();
            value.isAnonymous = anonymous;
            value.insideAnonymous = insideAnonymous;
            const auto location = astContext.getSourceManager().getPresumedLoc(item->getLocation());
            if (location.isValid())
            {
                value.location =
                    CppSourcePoint{pathFromUtf8(location.getFilename()), location.getLine(), location.getColumn()};
            }
            result.push_back(std::move(value));
        }
        // Every reopening may introduce different children, even when the namespace is canonicalized.
        collectNamespaces(*item, astContext, insideAnonymous || anonymous, seen, result);
    }
}

// EN: T10-002. The C++ namespace path of a context, including inline namespaces; nullopt inside an
//     anonymous namespace, a record or a function, where a name is not reachable by qualification.
// ES: T10-002. La ruta de namespaces C++ de un contexto, incluidos los inline; nullopt dentro de un
//     namespace anonimo, un record o una funcion, donde un nombre no se alcanza por calificacion.
std::optional<std::string> fullNamespacePath(const clang::DeclContext* context)
{
    std::vector<std::string> segments;
    for (; context && !context->isTranslationUnit(); context = context->getParent())
    {
        if (const auto* ns = llvm::dyn_cast<clang::NamespaceDecl>(context))
        {
            if (ns->isAnonymousNamespace())
            {
                return std::nullopt;
            }
            segments.push_back(ns->getNameAsString());
        }
        else if (!llvm::isa<clang::LinkageSpecDecl>(context) && !llvm::isa<clang::ExportDecl>(context))
        {
            return std::nullopt;
        }
    }
    std::string path;
    for (auto segment = segments.rbegin(); segment != segments.rend(); ++segment)
    {
        path += (path.empty() ? "" : "::") + *segment;
    }
    return path;
}

// EN: NM2/NM3. The object-like macros whose one token names a top-level namespace (`#define btInverseDynamics
//     btInverseDynamicsBullet3`): each is a namespace alias of that namespace, for its types (NM2) and its functions
//     and globals (NM3), as the preprocessor makes `btInverseDynamics::f` name `btInverseDynamicsBullet3::f`.
// ES: NM2/NM3. Las macros de objeto cuyo unico token nombra un namespace de nivel superior: cada una es un alias de
//     ese namespace, para sus tipos (NM2) y sus funciones y globales (NM3).
std::vector<std::pair<std::string, const clang::NamespaceDecl*>>
macroNamespaceAliases(clang::Preprocessor& preprocessor, clang::ASTContext& context)
{
    std::vector<std::pair<std::string, const clang::NamespaceDecl*>> aliases;
    for (const auto& [identifier, state] : preprocessor.macros())
    {
        const auto* info = identifier ? preprocessor.getMacroInfo(identifier) : nullptr;
        if (!info || info->isBuiltinMacro() || info->isFunctionLike() || info->getNumTokens() != 1)
        {
            continue;
        }
        const clang::Token& token = info->getReplacementToken(0);
        if (!token.is(clang::tok::identifier) || !token.getIdentifierInfo() || token.getIdentifierInfo() == identifier)
        {
            continue;
        }
        for (const auto* declaration :
             context.getTranslationUnitDecl()->lookup(clang::DeclarationName(token.getIdentifierInfo())))
        {
            if (const auto* space = llvm::dyn_cast<clang::NamespaceDecl>(declaration))
            {
                aliases.emplace_back(identifier->getName().str(), space);
                break;
            }
        }
    }
    return aliases;
}

// EN: L-085. An object-like macro whose expansion is a single identifier naming a top-level type
//     (e.g. UCRT `#define _stat _stat64i32`, where `_stat64i32` names both a function and `struct _stat64i32`)
//     acts as a type alias in addition to any function-alias role.
// ES: L-085. Una macro de objeto cuya expansion es un identificador que nombra un tipo de nivel superior
//     (ej. UCRT `#define _stat _stat64i32`) actua como alias de tipo ademas de su rol de alias de funcion.
void addMacroTypeAliases(clang::Preprocessor& preprocessor, clang::ASTContext& astContext,
                         std::vector<CppTypeAliasDeclaration>& result)
{
    const auto& sources = astContext.getSourceManager();
    auto* tu = astContext.getTranslationUnitDecl();
    std::set<std::string> known;
    for (const auto& value : result)
    {
        known.insert(value.qualifiedName);
    }
    for (const auto* declaration : tu->decls())
    {
        if (const auto* type = llvm::dyn_cast<clang::TypeDecl>(declaration);
            type && !type->isImplicit() && !type->getName().empty())
        {
            known.insert(type->getNameAsString());
        }
    }
    for (const auto& [identifier, state] : preprocessor.macros())
    {
        const auto* info = identifier ? preprocessor.getMacroInfo(identifier) : nullptr;
        if (!info || info->isFunctionLike() || info->isBuiltinMacro() || info->getNumTokens() != 1)
        {
            continue;
        }
        const auto location = info->getDefinitionLoc();
        if (location.isInvalid() || sources.isWrittenInBuiltinFile(location) ||
            sources.isWrittenInCommandLineFile(location) || sources.isWrittenInScratchSpace(location))
        {
            continue;
        }
        const std::string name = identifier->getName().str();
        if (name.empty() || name.starts_with("__nsc_") || known.contains(name))
        {
            continue;
        }
        if (sources.isInSystemHeader(location) && name.size() >= 2 && name[0] == '_' &&
            (name[1] == '_' || (name[1] >= 'A' && name[1] <= 'Z')))
        {
            continue;
        }
        const clang::MacroInfo* current = info;
        const clang::IdentifierInfo* targetId = nullptr;
        std::set<const clang::MacroInfo*> seen{current};
        for (unsigned depth = 0; depth < 8; ++depth)
        {
            if (current->getNumTokens() != 1)
            {
                targetId = nullptr;
                break;
            }
            const auto* tokenId = current->tokens().front().getIdentifierInfo();
            if (!tokenId)
            {
                targetId = nullptr;
                break;
            }
            const auto* next = preprocessor.getMacroInfo(tokenId);
            if (!next || next->isBuiltinMacro())
            {
                targetId = tokenId;
                break;
            }
            if (next->isFunctionLike() || !seen.insert(next).second)
            {
                targetId = nullptr;
                break;
            }
            current = next;
        }
        if (!targetId)
        {
            continue;
        }
        const clang::TypeDecl* targetType = nullptr;
        for (const clang::NamedDecl* decl : tu->lookup(clang::DeclarationName(targetId)))
        {
            if (const auto* td = llvm::dyn_cast<clang::TypedefNameDecl>(decl))
            {
                targetType = td;
                break;
            }
            if (const auto* tag = llvm::dyn_cast<clang::TagDecl>(decl))
            {
                const auto* cxx = llvm::dyn_cast<clang::CXXRecordDecl>(tag);
                if (llvm::isa<clang::ClassTemplateSpecializationDecl>(tag) || (cxx && cxx->getDescribedClassTemplate()))
                {
                    continue;
                }
                if (const auto* def = tag->getDefinition())
                {
                    tag = def;
                }
                targetType = tag;
            }
        }
        if (!targetType)
        {
            continue;
        }
        clang::QualType named;
        if (const auto* td = llvm::dyn_cast<clang::TypedefNameDecl>(targetType))
        {
            named = td->getUnderlyingType();
        }
        else if (const auto* tag = llvm::dyn_cast<clang::TagDecl>(targetType))
        {
            named = astContext.getCanonicalTagType(tag);
        }
        if (named.isNull())
        {
            continue;
        }
        CppTypeAliasDeclaration value;
        value.name = name;
        value.qualifiedName = name;
        value.underlyingType = describeType(named, astContext);
        if (const auto usr = declarationUsr(targetType))
        {
            value.clangUsr = *usr + "@nsc-macro-type:" + name;
        }
        const auto presumed = sources.getPresumedLoc(location);
        if (presumed.isValid())
        {
            value.location =
                CppSourcePoint{pathFromUtf8(presumed.getFilename()), presumed.getLine(), presumed.getColumn()};
        }
        known.insert(name);
        result.push_back(std::move(value));
    }
}

// EN: T19-005. A namespace alias `namespace A = B;` names every type of B as A::T, and the types of the
//     namespaces nested in B as A::N::T, as C++ qualified lookup does. Each such name becomes a type alias of
//     the type it names, so NativeSharp resolves `A.T` like `B.T`. Inline namespaces add no segment. Class
//     templates, their specializations and the names B already has under the alias are left out.
// ES: T19-005. Un alias de namespace `namespace A = B;` nombra cada tipo de B como A::T, y los tipos de los
//     namespaces anidados en B como A::N::T, como la busqueda calificada de C++. Cada nombre se vuelve un alias
//     del tipo que nombra, asi que NativeSharp resuelve `A.T` como `B.T`. Los namespaces inline no agregan
//     segmento. Quedan fuera las plantillas de clase, sus especializaciones y los nombres que ya existen.
void addNamespaceAliasTypeNames(
    clang::ASTContext& astContext, std::vector<CppTypeAliasDeclaration>& result,
    const std::vector<std::pair<std::string, const clang::NamespaceDecl*>>& macroAliases = {})
{
    // EN: T19-005. Also a using-directive `using namespace B;` in a namespace N or in the global namespace, which
    //     names the types of B as N::T (or T), and a using-declaration `using B::T;`, which names one type. The
    //     names a scope declares itself are kept, as C++ lookup does.
    // ES: T19-005. Tambien una directiva `using namespace B;` en un namespace N o en el global, que nombra los
    //     tipos de B como N::T (o T), y una declaracion `using B::T;`, que nombra un tipo. Se conservan los
    //     nombres que el ambito declara el mismo, como la busqueda de C++.
    std::vector<std::tuple<std::string, const clang::NamespaceDecl*, const clang::Decl*>> aliases;
    std::vector<std::pair<std::string, const clang::UsingShadowDecl*>> shadows;
    std::function<void(const clang::DeclContext&)> visit = [&](const clang::DeclContext& scope)
    {
        for (const auto* declaration : scope.decls())
        {
            if (const auto* alias = llvm::dyn_cast<clang::NamespaceAliasDecl>(declaration))
            {
                const auto* target = alias->getNamespace();
                const auto here = fullNamespacePath(alias->getDeclContext());
                if (target && here && fullNamespacePath(target))
                {
                    aliases.emplace_back((here->empty() ? "" : *here + "::") + alias->getNameAsString(), target, alias);
                }
            }
            else if (const auto* directive = llvm::dyn_cast<clang::UsingDirectiveDecl>(declaration))
            {
                const auto* target = directive->getNominatedNamespace();
                const auto here = fullNamespacePath(directive->getDeclContext());
                const auto there = target ? fullNamespacePath(target) : std::nullopt;
                if (target && here && there && !there->empty() && *here != *there)
                {
                    aliases.emplace_back(*here, target, directive);
                }
            }
            else if (const auto* shadow = llvm::dyn_cast<clang::UsingShadowDecl>(declaration))
            {
                const auto here = fullNamespacePath(shadow->getDeclContext());
                if (here && llvm::isa<clang::TypeDecl>(shadow->getTargetDecl()))
                {
                    shadows.emplace_back(*here, shadow);
                }
            }
            else if (const auto* nested = llvm::dyn_cast<clang::NamespaceDecl>(declaration))
            {
                if (!nested->isAnonymousNamespace())
                {
                    visit(*nested);
                }
            }
            else if (const auto* linkage = llvm::dyn_cast<clang::LinkageSpecDecl>(declaration))
            {
                visit(*linkage);
            }
        }
    };
    visit(*astContext.getTranslationUnitDecl());
    // EN: NM2. An object-like macro naming a top-level namespace (`#define btInverseDynamics
    //     btInverseDynamicsBullet3`) names its types as an alias of that namespace does.
    // ES: NM2. Una macro de objeto que nombra un namespace de nivel superior nombra sus tipos como lo hace un alias
    //     de ese namespace.
    for (const auto& [name, target] : macroAliases)
    {
        if (target)
        {
            aliases.emplace_back(name, target, target);
        }
    }
    if (aliases.empty() && shadows.empty())
    {
        return;
    }
    std::set<std::string> known;
    for (const auto& value : result)
    {
        known.insert(value.qualifiedName);
    }
    const auto join = [](const std::string& prefix, const std::string& name)
    {
        return prefix.empty() ? name : prefix + "::" + name;
    };
    // EN: the types the scopes declare themselves hide the names a directive brings.
    // ES: los tipos que declaran los propios ambitos ocultan los nombres que trae una directiva.
    std::function<void(const clang::DeclContext&, const std::string&)> declare =
        [&](const clang::DeclContext& scope, const std::string& prefix)
    {
        for (const auto* declaration : scope.decls())
        {
            if (const auto* nested = llvm::dyn_cast<clang::NamespaceDecl>(declaration))
            {
                if (!nested->isAnonymousNamespace())
                {
                    declare(*nested, nested->isInline() ? prefix : join(prefix, nested->getNameAsString()));
                }
            }
            else if (const auto* linkage = llvm::dyn_cast<clang::LinkageSpecDecl>(declaration))
            {
                declare(*linkage, prefix);
            }
            else if (const auto* type = llvm::dyn_cast<clang::TypeDecl>(declaration))
            {
                if (!type->isImplicit() && !type->getName().empty())
                {
                    known.insert(join(prefix, type->getNameAsString()));
                }
            }
        }
    };
    declare(*astContext.getTranslationUnitDecl(), "");
    const auto aliasedType = [&](const clang::TypeDecl& type) -> clang::QualType
    {
        if (const auto* typedefName = llvm::dyn_cast<clang::TypedefNameDecl>(&type))
        {
            return typedefName->getUnderlyingType();
        }
        if (const auto* tag = llvm::dyn_cast<clang::TagDecl>(&type))
        {
            const auto* record = llvm::dyn_cast<clang::CXXRecordDecl>(tag);
            if (llvm::isa<clang::ClassTemplateSpecializationDecl>(tag) ||
                (record && record->getDescribedClassTemplate()))
            {
                return {};
            }
            return astContext.getCanonicalTagType(tag);
        }
        return {};
    };
    const auto push = [&](const clang::TypeDecl& type, const std::string& qualified, const clang::Decl& origin)
    {
        const clang::QualType named = aliasedType(type);
        if (named.isNull())
        {
            return;
        }
        CppTypeAliasDeclaration value;
        value.name = type.getNameAsString();
        value.qualifiedName = qualified;
        value.underlyingType = describeType(named, astContext);
        // EN: T19-005. The name has no declaration of its own: its identity is the named type's and the name, so a
        //     precompiled template can carry it.
        // ES: T19-005. El nombre no tiene declaracion propia: su identidad es la del tipo nombrado y el nombre, para
        //     que una plantilla precompilada pueda llevarlo.
        if (const auto usr = declarationUsr(&type))
        {
            value.clangUsr = *usr + "@nsc-name:" + qualified;
        }
        const auto location = astContext.getSourceManager().getPresumedLoc(origin.getLocation());
        if (location.isValid())
        {
            value.location =
                CppSourcePoint{pathFromUtf8(location.getFilename()), location.getLine(), location.getColumn()};
        }
        result.push_back(std::move(value));
    };
    for (const auto& [here, shadow] : shadows)
    {
        const auto* type = llvm::cast<clang::TypeDecl>(shadow->getTargetDecl());
        if (type->getName().empty())
        {
            continue;
        }
        const std::string qualified = join(here, type->getNameAsString());
        if (known.insert(qualified).second)
        {
            push(*type, qualified, *shadow);
        }
    }
    std::function<void(const clang::DeclContext&, const std::string&, const clang::Decl&, unsigned)> add =
        [&](const clang::DeclContext& scope, const std::string& prefix, const clang::Decl& alias, unsigned depth)
    {
        if (depth > 16)
        {
            return;
        }
        for (const auto* declaration : scope.decls())
        {
            if (const auto* nested = llvm::dyn_cast<clang::NamespaceDecl>(declaration))
            {
                if (nested->isAnonymousNamespace())
                {
                    continue;
                }
                add(*nested, nested->isInline() ? prefix : join(prefix, nested->getNameAsString()), alias, depth + 1);
                continue;
            }
            if (const auto* linkage = llvm::dyn_cast<clang::LinkageSpecDecl>(declaration))
            {
                add(*linkage, prefix, alias, depth + 1);
                continue;
            }
            const auto* type = llvm::dyn_cast<clang::TypeDecl>(declaration);
            if (!type || type->isImplicit() || type->getName().empty())
            {
                continue;
            }
            const std::string qualified = join(prefix, type->getNameAsString());
            if (aliasedType(*type).isNull() || !known.insert(qualified).second)
            {
                continue;
            }
            push(*type, qualified, alias);
        }
    };
    for (const auto& [prefix, target, alias] : aliases)
    {
        for (const auto* reopening : target->redecls())
        {
            add(*reopening, prefix, *alias, 0);
        }
    }
}

// EN: IN2. A type a public base of a record declares is also named through the record (`D::N` for `B::N` when D
//     derives from B), as C++ member lookup finds it: `btGjkPairDetector::ClosestPointInput` is the
//     ClosestPointInput of btDiscreteCollisionDetectorInterface. Each such name becomes a type alias of the type
//     it names, as a namespace alias does (T19-005). A name the record declares itself, or one two bases give, is
//     left out; class templates and their specializations too. Only records defined directly in a namespace.
// ES: IN2. Un tipo que declara una base publica de un record tambien se nombra a traves del record (`D::N` por
//     `B::N`), como lo encuentra la busqueda de miembros de C++. Cada nombre se vuelve un alias del tipo que nombra,
//     como con un alias de namespace (T19-005). Se omiten los nombres que el record declara y los que dan dos bases,
//     y las plantillas de clase y sus especializaciones. Solo records definidos directamente en un namespace.
void addInheritedNestedTypeNames(clang::ASTContext& astContext, std::vector<CppTypeAliasDeclaration>& result)
{
    std::set<std::string> known;
    for (const auto& value : result)
    {
        known.insert(value.qualifiedName);
    }
    const auto isTemplateRecord = [](const clang::CXXRecordDecl* record)
    {
        return llvm::isa<clang::ClassTemplateSpecializationDecl>(record) || record->getDescribedClassTemplate();
    };
    std::vector<CppTypeAliasDeclaration> added;
    const auto visitRecord = [&](const clang::CXXRecordDecl& record)
    {
        if (!record.isThisDeclarationADefinition() || isTemplateRecord(&record) || record.getName().empty())
        {
            return;
        }
        const auto path = fullNamespacePath(record.getDeclContext());
        if (!path)
        {
            return;
        }
        const std::string recordName = (path->empty() ? "" : *path + "::") + record.getNameAsString();
        std::set<std::string> own;
        for (const auto* declaration : record.decls())
        {
            if (const auto* type = llvm::dyn_cast<clang::TypeDecl>(declaration);
                type && !type->isImplicit() && !type->getName().empty())
            {
                own.insert(type->getNameAsString());
            }
        }
        // name -> the base types that declare it (several: ambiguous in C++, left out)
        std::map<std::string, std::vector<const clang::TypeDecl*>> inherited;
        std::set<const clang::CXXRecordDecl*> visited;
        std::function<void(const clang::CXXRecordDecl&, unsigned)> collect =
            [&](const clang::CXXRecordDecl& derived, unsigned depth)
        {
            if (depth > 16 || !derived.hasDefinition())
            {
                return;
            }
            for (const auto& base : derived.getDefinition()->bases())
            {
                if (base.getAccessSpecifier() != clang::AS_public)
                {
                    continue;
                }
                const auto* baseRecord = base.getType()->getAsCXXRecordDecl();
                if (!baseRecord || !baseRecord->hasDefinition())
                {
                    continue;
                }
                baseRecord = baseRecord->getDefinition();
                if (!visited.insert(baseRecord).second)
                {
                    continue;
                }
                for (const auto* declaration : baseRecord->decls())
                {
                    const auto* type = llvm::dyn_cast<clang::TypeDecl>(declaration);
                    if (!type || type->isImplicit() || type->getName().empty() ||
                        type->getAccess() == clang::AS_private)
                    {
                        continue;
                    }
                    if (const auto* nested = llvm::dyn_cast<clang::CXXRecordDecl>(type);
                        nested && isTemplateRecord(nested))
                    {
                        continue;
                    }
                    if (!llvm::isa<clang::TagDecl>(type) && !llvm::isa<clang::TypedefNameDecl>(type))
                    {
                        continue;
                    }
                    auto& found = inherited[type->getNameAsString()];
                    if (std::find(found.begin(), found.end(), type) == found.end())
                    {
                        found.push_back(type);
                    }
                }
                collect(*baseRecord, depth + 1);
            }
        };
        collect(record, 0);
        for (const auto& [name, types] : inherited)
        {
            if (types.size() != 1 || own.contains(name))
            {
                continue;
            }
            const std::string qualified = recordName + "::" + name;
            if (!known.insert(qualified).second)
            {
                continue;
            }
            const clang::TypeDecl& type = *types.front();
            clang::QualType named;
            if (const auto* typedefName = llvm::dyn_cast<clang::TypedefNameDecl>(&type))
            {
                named = typedefName->getUnderlyingType();
            }
            else
            {
                named = astContext.getCanonicalTagType(llvm::cast<clang::TagDecl>(&type));
            }
            CppTypeAliasDeclaration value;
            value.name = name;
            value.qualifiedName = qualified;
            value.underlyingType = describeType(named, astContext);
            if (const auto usr = declarationUsr(&type))
            {
                value.clangUsr = *usr + "@nsc-name:" + qualified;
            }
            const auto location = astContext.getSourceManager().getPresumedLoc(record.getLocation());
            if (location.isValid())
            {
                value.location =
                    CppSourcePoint{pathFromUtf8(location.getFilename()), location.getLine(), location.getColumn()};
            }
            added.push_back(std::move(value));
        }
    };
    std::function<void(const clang::DeclContext&, unsigned)> visit =
        [&](const clang::DeclContext& scope, unsigned depth)
    {
        if (depth > 32)
        {
            return;
        }
        for (const auto* declaration : scope.decls())
        {
            if (const auto* nested = llvm::dyn_cast<clang::NamespaceDecl>(declaration))
            {
                if (!nested->isAnonymousNamespace())
                {
                    visit(*nested, depth + 1);
                }
            }
            else if (const auto* linkage = llvm::dyn_cast<clang::LinkageSpecDecl>(declaration))
            {
                visit(*linkage, depth + 1);
            }
            else if (const auto* record = llvm::dyn_cast<clang::CXXRecordDecl>(declaration))
            {
                visitRecord(*record);
            }
        }
    };
    visit(*astContext.getTranslationUnitDecl(), 0);
    for (auto& value : added)
    {
        result.push_back(std::move(value));
    }
}

// N-3: Public nested types (typedefs, aliases, and non-template tags, including unambiguous public inherited ones)
//     of instantiated class template specializations (`std::vector<int>::const_iterator`) and of record type aliases
//     (`Ogre::StringVector::const_iterator`) are published as qualified aliases so NativeSharp resolves them directly.
void addRecordNestedTypeAliases(clang::ASTContext& astContext, std::vector<CppTypeAliasDeclaration>& result)
{
    std::set<std::string> known;
    for (const auto& value : result)
    {
        known.insert(value.qualifiedName);
    }
    const auto isTemplateRecord = [](const clang::CXXRecordDecl* record)
    {
        return llvm::isa<clang::ClassTemplateSpecializationDecl>(record) || record->getDescribedClassTemplate();
    };
    std::unordered_map<std::string, const clang::CXXRecordDecl*> recordsByUsr;
    std::vector<std::pair<std::string, const clang::CXXRecordDecl*>> targets;
    const auto registerRecord = [&](const clang::CXXRecordDecl& record)
    {
        if (!record.isCompleteDefinition() || record.isDependentContext() || record.isInvalidDecl())
        {
            return;
        }
        if (const auto usr = declarationUsr(&record))
        {
            recordsByUsr.try_emplace(*usr, &record);
        }
    };
    std::function<void(const clang::DeclContext&, unsigned)> collectRecordsMap =
        [&](const clang::DeclContext& scope, unsigned depth)
    {
        if (depth > 32)
        {
            return;
        }
        for (const auto* declaration : scope.decls())
        {
            if (const auto* nested = llvm::dyn_cast<clang::NamespaceDecl>(declaration))
            {
                if (nested->isAnonymousNamespace())
                {
                    continue;
                }
                if (nested->getParent()->isTranslationUnit() &&
                    nested->getName() ==
                        llvm::StringRef(cppNativeStructNamespace.data(), cppNativeStructNamespace.size()))
                {
                    continue;
                }
                collectRecordsMap(*nested, depth + 1);
            }
            else if (const auto* linkage = llvm::dyn_cast<clang::LinkageSpecDecl>(declaration))
            {
                collectRecordsMap(*linkage, depth + 1);
            }
            else if (const auto* classTemplate = llvm::dyn_cast<clang::ClassTemplateDecl>(declaration))
            {
                for (const auto* spec : classTemplate->specializations())
                {
                    if (!spec->isCompleteDefinition() || spec->isInvalidDecl() || spec->isDependentContext())
                    {
                        continue;
                    }
                    registerRecord(*spec);
                    if (const auto specName = cppSpecializationName(*spec))
                    {
                        if (const auto path = fullNamespacePath(spec->getDeclContext()))
                        {
                            targets.emplace_back((path->empty() ? "" : *path + "::") + *specName, spec);
                        }
                    }
                    collectRecordsMap(*spec, depth + 1);
                }
            }
            else if (const auto* record = llvm::dyn_cast<clang::CXXRecordDecl>(declaration))
            {
                if (!record->isThisDeclarationADefinition() || record->isDependentContext() ||
                    record->isInvalidDecl() || record->getDescribedClassTemplate())
                {
                    continue;
                }
                registerRecord(*record);
                collectRecordsMap(*record, depth + 1);
            }
        }
    };
    collectRecordsMap(*astContext.getTranslationUnitDecl(), 0);
    const std::size_t existingCount = result.size();
    for (std::size_t i = 0; i < existingCount; ++i)
    {
        const auto& alias = result[i];
        if (alias.underlyingType.kind != CppTypeKind::Record || !alias.underlyingType.recordIdentity ||
            !alias.underlyingType.recordIdentity->clangUsr)
        {
            continue;
        }
        if (const auto found = recordsByUsr.find(*alias.underlyingType.recordIdentity->clangUsr);
            found != recordsByUsr.end())
        {
            targets.emplace_back(alias.qualifiedName, found->second);
        }
    }
    std::vector<CppTypeAliasDeclaration> added;
    for (const auto& [prefix, record] : targets)
    {
        if (!record || !record->hasDefinition())
        {
            continue;
        }
        const auto* def = record->getDefinition();
        std::set<std::string> own;
        const auto emitMember = [&](const std::string& memberName, const clang::TypeDecl& type)
        {
            const std::string qualified = prefix + "::" + memberName;
            if (!known.insert(qualified).second)
            {
                return;
            }
            clang::QualType named;
            if (const auto* typedefName = llvm::dyn_cast<clang::TypedefNameDecl>(&type))
            {
                named = typedefName->getUnderlyingType();
            }
            else
            {
                named = astContext.getCanonicalTagType(llvm::cast<clang::TagDecl>(&type));
            }
            if (named.isNull() || named->isDependentType())
            {
                return;
            }
            CppTypeAliasDeclaration value;
            value.name = memberName;
            value.qualifiedName = qualified;
            value.underlyingType = describeType(named, astContext);
            if (const auto usr = declarationUsr(&type))
            {
                value.clangUsr = *usr + "@nsc-name:" + qualified;
            }
            const auto location = astContext.getSourceManager().getPresumedLoc(type.getLocation());
            if (location.isValid())
            {
                value.location =
                    CppSourcePoint{pathFromUtf8(location.getFilename()), location.getLine(), location.getColumn()};
            }
            added.push_back(std::move(value));
        };
        for (const auto* declaration : def->decls())
        {
            const auto* type = llvm::dyn_cast<clang::TypeDecl>(declaration);
            if (!type || type->isImplicit() || type->getName().empty() || type->getAccess() != clang::AS_public)
            {
                continue;
            }
            if (const auto* nested = llvm::dyn_cast<clang::CXXRecordDecl>(type); nested && isTemplateRecord(nested))
            {
                continue;
            }
            if (!llvm::isa<clang::TagDecl>(type) && !llvm::isa<clang::TypedefNameDecl>(type))
            {
                continue;
            }
            const std::string memberName = type->getNameAsString();
            own.insert(memberName);
            emitMember(memberName, *type);
        }
        std::map<std::string, std::vector<const clang::TypeDecl*>> inherited;
        std::set<const clang::CXXRecordDecl*> visited;
        std::function<void(const clang::CXXRecordDecl&, unsigned)> collectBases =
            [&](const clang::CXXRecordDecl& derived, unsigned depth)
        {
            if (depth > 16 || !derived.hasDefinition())
            {
                return;
            }
            for (const auto& base : derived.getDefinition()->bases())
            {
                if (base.getAccessSpecifier() != clang::AS_public)
                {
                    continue;
                }
                const auto* baseRecord = base.getType()->getAsCXXRecordDecl();
                if (!baseRecord || !baseRecord->hasDefinition())
                {
                    continue;
                }
                baseRecord = baseRecord->getDefinition();
                if (!visited.insert(baseRecord).second)
                {
                    continue;
                }
                for (const auto* declaration : baseRecord->decls())
                {
                    const auto* type = llvm::dyn_cast<clang::TypeDecl>(declaration);
                    if (!type || type->isImplicit() || type->getName().empty() || type->getAccess() != clang::AS_public)
                    {
                        continue;
                    }
                    if (const auto* nested = llvm::dyn_cast<clang::CXXRecordDecl>(type);
                        nested && isTemplateRecord(nested))
                    {
                        continue;
                    }
                    if (!llvm::isa<clang::TagDecl>(type) && !llvm::isa<clang::TypedefNameDecl>(type))
                    {
                        continue;
                    }
                    auto& found = inherited[type->getNameAsString()];
                    if (std::find(found.begin(), found.end(), type) == found.end())
                    {
                        found.push_back(type);
                    }
                }
                collectBases(*baseRecord, depth + 1);
            }
        };
        collectBases(*def, 0);
        for (const auto& [memberName, types] : inherited)
        {
            if (types.size() == 1 && !own.contains(memberName))
            {
                emitMember(memberName, *types.front());
            }
        }
    }
    for (auto& value : added)
    {
        result.push_back(std::move(value));
    }
}

// IN1. A record or enum declared in an inline namespace keeps that namespace in its identity
//     (N::I::T), but C++ also names it N::T when the shorter name is not ambiguous. Each such shorter
//     name becomes a type alias of the type, like the names of a namespace alias, so NativeSharp
//     resolves `N.T` like `N.I.T`. Clang's qualified name drops exactly the inline segments that are
//     redundant for the name, which is the rule of C++ qualified lookup. Typedefs already carry that
//     name; class templates, their specializations and types nested in records are left out.
void addInlineNamespaceTypeNames(clang::ASTContext& astContext, std::vector<CppTypeAliasDeclaration>& result)
{
    std::set<std::string> known;
    for (const auto& value : result)
    {
        known.insert(value.qualifiedName);
    }
    std::set<const clang::Decl*> seen;
    std::function<void(const clang::DeclContext&, bool)> visit = [&](const clang::DeclContext& scope, bool insideInline)
    {
        for (const auto* declaration : scope.decls())
        {
            if (const auto* nested = llvm::dyn_cast<clang::NamespaceDecl>(declaration))
            {
                if (!nested->isAnonymousNamespace())
                {
                    visit(*nested, insideInline || nested->isInline());
                }
                continue;
            }
            if (const auto* linkage = llvm::dyn_cast<clang::LinkageSpecDecl>(declaration))
            {
                visit(*linkage, insideInline);
                continue;
            }
            if (!insideInline)
            {
                continue;
            }
            const auto* tag = llvm::dyn_cast<clang::TagDecl>(declaration);
            if (!tag || tag->isImplicit() || tag->getName().empty())
            {
                continue;
            }
            const auto* record = llvm::dyn_cast<clang::CXXRecordDecl>(tag);
            if (llvm::isa<clang::ClassTemplateSpecializationDecl>(tag) ||
                (record && record->getDescribedClassTemplate()))
            {
                continue;
            }
            if (!seen.insert(tag->getCanonicalDecl()).second)
            {
                continue;
            }
            if (const auto* definition = tag->getDefinition())
            {
                tag = definition;
            }
            const auto path = fullNamespacePath(tag->getDeclContext());
            if (!path)
            {
                continue;
            }
            const std::string full = path->empty() ? tag->getNameAsString() : *path + "::" + tag->getNameAsString();
            const std::string spelled = tag->getQualifiedNameAsString();
            if (spelled == full || !known.insert(spelled).second)
            {
                continue;
            }
            CppTypeAliasDeclaration value;
            value.name = tag->getNameAsString();
            value.qualifiedName = spelled;
            value.underlyingType = describeType(astContext.getCanonicalTagType(tag), astContext);
            // The name has no declaration of its own: its identity is the type's and the name, as for the
            // names of a namespace alias.
            if (const auto usr = declarationUsr(tag))
            {
                value.clangUsr = *usr + "@nsc-name:" + spelled;
            }
            const auto location = astContext.getSourceManager().getPresumedLoc(tag->getLocation());
            if (location.isValid())
            {
                value.location =
                    CppSourcePoint{pathFromUtf8(location.getFilename()), location.getLine(), location.getColumn()};
            }
            result.push_back(std::move(value));
        }
    };
    visit(*astContext.getTranslationUnitDecl(), false);
}

// EN: T10-002. Namespace aliases, using-declarations and using-directives at namespace scope give a
//     function further qualified names. A namespace alias reaches every function in its target namespace
//     and in the namespaces nested in it; a using-declaration names only the functions it brings in. A
//     using-directive in a named namespace N makes N::f find the function f of the nominated namespace,
//     transitively, unless N itself declares an f, as C++ qualified lookup does.
// ES: T10-002. Los alias de namespace y las declaraciones y directivas using en un namespace dan a una
//     funcion otros nombres calificados. Un alias alcanza cada funcion de su namespace destino y de los
//     anidados; una declaracion using nombra solo las funciones que introduce. Una directiva using en un
//     namespace con nombre N hace que N::f encuentre la funcion f del namespace nominado, de forma
//     transitiva, salvo que N declare su propia f, como la busqueda calificada de C++.
void addAlternateFunctionNames(
    clang::ASTContext& context, std::vector<CppFunctionDeclaration>& functions,
    const std::vector<std::pair<std::string, const clang::NamespaceDecl*>>& macroAliases = {})
{
    std::vector<std::pair<std::string, std::string>> aliases;    // alias path, target path
    std::vector<std::pair<std::string, std::string>> directives; // namespace path, nominated path
    std::vector<std::pair<std::string, std::string>> shadows;    // target USR, alternate qualified name
    std::function<void(const clang::DeclContext&)> visit = [&](const clang::DeclContext& scope)
    {
        for (const auto* declaration : scope.decls())
        {
            if (const auto* alias = llvm::dyn_cast<clang::NamespaceAliasDecl>(declaration))
            {
                const auto* target = alias->getNamespace();
                const auto here = fullNamespacePath(alias->getDeclContext());
                const auto there = target ? fullNamespacePath(target) : std::nullopt;
                if (here && there && !there->empty())
                {
                    aliases.emplace_back((here->empty() ? "" : *here + "::") + alias->getNameAsString(), *there);
                }
            }
            else if (const auto* directive = llvm::dyn_cast<clang::UsingDirectiveDecl>(declaration))
            {
                const auto* nominated = directive->getNominatedNamespace();
                const auto here = fullNamespacePath(directive->getDeclContext());
                const auto there = nominated ? fullNamespacePath(nominated) : std::nullopt;
                // EN: T19-005. Also a directive of the global namespace (`using namespace T;`), which names T::f as f.
                // ES: T19-005. Tambien una directiva del namespace global, que nombra T::f como f.
                if (here && there && !there->empty() && *here != *there)
                {
                    directives.emplace_back(*here, *there);
                }
            }
            else if (const auto* shadow = llvm::dyn_cast<clang::UsingShadowDecl>(declaration))
            {
                const auto* function = llvm::dyn_cast<clang::FunctionDecl>(shadow->getTargetDecl());
                const auto here = fullNamespacePath(shadow->getDeclContext());
                const auto usr = function ? declarationUsr(function) : std::nullopt;
                if (function && here && usr)
                {
                    shadows.emplace_back(*usr, (here->empty() ? "" : *here + "::") + function->getNameAsString());
                }
            }
            else if (const auto* nested = llvm::dyn_cast<clang::NamespaceDecl>(declaration))
            {
                if (!nested->isAnonymousNamespace())
                {
                    visit(*nested);
                }
            }
            else if (const auto* linkage = llvm::dyn_cast<clang::LinkageSpecDecl>(declaration))
            {
                visit(*linkage);
            }
        }
    };
    visit(*context.getTranslationUnitDecl());
    // NM3: a macro alias names the functions of its namespace. / Un alias de macro nombra las funciones del namespace.
    for (const auto& [name, target] : macroAliases)
    {
        if (const auto there = target ? fullNamespacePath(target) : std::nullopt; there && !there->empty())
        {
            aliases.emplace_back(name, *there);
        }
    }
    if (aliases.empty() && shadows.empty() && directives.empty())
    {
        return;
    }
    // A name a namespace declares itself (directly, through an inline namespace or a using-declaration)
    // hides the same name reached through a using-directive.
    std::set<std::string> declared;
    for (const auto& function : functions)
    {
        declared.insert(function.qualifiedName);
        declared.insert(function.alternateQualifiedNames.begin(), function.alternateQualifiedNames.end());
    }
    for (const auto& shadow : shadows)
    {
        declared.insert(shadow.second);
    }
    for (auto& function : functions)
    {
        if (function.languageLinkage == CppLanguageLinkage::C && !context.getLangOpts().CPlusPlus)
        {
            continue;
        }
        std::vector<std::string> names{function.qualifiedName};
        names.insert(names.end(), function.alternateQualifiedNames.begin(), function.alternateQualifiedNames.end());
        for (const auto& [usr, alternate] : shadows)
        {
            if (function.clangUsr && *function.clangUsr == usr)
            {
                names.push_back(alternate);
            }
        }
        // Each new name is expanded again, so aliases and directives compose; the bound keeps a cycle of
        // directives finite.
        for (std::size_t next = 0; next < names.size() && names.size() < 64; ++next)
        {
            const auto separator = names[next].rfind("::");
            if (separator == std::string::npos)
            {
                continue;
            }
            const auto path = names[next].substr(0, separator);
            std::vector<std::string> reached;
            for (const auto& [alias, target] : aliases)
            {
                if (path == target || path.starts_with(target + "::"))
                {
                    reached.push_back(alias + path.substr(target.size()) + "::" + function.name);
                }
            }
            for (const auto& [scope, target] : directives)
            {
                if (path == target || path.starts_with(target + "::"))
                {
                    auto alternate = scope + path.substr(target.size()) + "::" + function.name;
                    if (alternate.starts_with("::"))
                    {
                        alternate.erase(0, 2);
                    }
                    if (!declared.contains(alternate))
                    {
                        reached.push_back(std::move(alternate));
                    }
                }
            }
            for (auto& alternate : reached)
            {
                if (std::find(names.begin(), names.end(), alternate) == names.end())
                {
                    names.push_back(std::move(alternate));
                }
            }
        }
        for (auto& alternate : names)
        {
            if (alternate != function.qualifiedName &&
                std::find(function.alternateQualifiedNames.begin(), function.alternateQualifiedNames.end(),
                          alternate) == function.alternateQualifiedNames.end())
            {
                function.alternateQualifiedNames.push_back(std::move(alternate));
            }
        }
    }
}

// EN: X2-05, EK1. The vague-linkage definitions a generated adapter may reach (a function template specialization,
//     the members of a class template specialization, inline functions, also an inline function defined outside
//     its class) are offered to the code generator after the adapter's own functions: Clang defers them and
//     emits only those the adapter reaches, which Sema instantiated without this generator attached.
// AB0 S5 (T075): the declarations in alreadyOffered were handed to the generator by the caller and are not offered
// again; the single-declaration form below keeps the old signature.
// AB0 S4 (T095): the definitions come from a CppVagueLinkageIndex (its walk is the one that was here, T092): the
// session's own index when the context is the session AST, a fresh one for any other unit (thunk, adapter or macro
// snippet). Same definitions, same order.
// EN: AB0 I3. A file-scope or inline variable with a dynamic initializer (e.g. Bullet's `static btInfMaskConverter
//     btInfinityMask = 0x7F800000;`) or a non-trivial destructor cannot be deferred by Clang's CodeGenModule: calling
//     HandleTopLevelDecl on it unconditionally emits `.CRT$XCU` (`_GLOBAL__sub_I_...`) into every generated object
//     even when nothing in that object references the variable. Such variables must not be eagerly offered in closure.
// ES: AB0 I3. Una variable de ambito de archivo o inline con inicializador dinamico (p. ej. `btInfinityMask` de
//     Bullet) o destructor no trivial no puede diferirse en CodeGenModule de Clang: llamar HandleTopLevelDecl sobre
//     ella emite `.CRT$XCU` incondicionalmente en cada objeto aunque nadie la referencie. No debe ofrecerse en closure.
bool varHasDynamicInitOrDestruction(const clang::VarDecl& variable, const clang::ASTContext& context)
{
    if (variable.isTemplated() || variable.getType()->isDependentType())
    {
        return false;
    }
    if (variable.needsDestruction(context) != clang::QualType::DK_none)
    {
        return true;
    }
    if (!variable.hasInit())
    {
        return false;
    }
    return !variable.hasConstantInitialization();
}

bool offerVagueLinkageDefinitions(clang::CodeGenerator& generator, clang::ASTContext& context,
                                  const std::set<const clang::Decl*>& alreadyOffered,
                                  CppVagueLinkageIndex* index = nullptr)
{
    std::optional<CppVagueLinkageIndex> local;
    if (index == nullptr)
    {
        local.emplace();
        local->refresh(context, 0);
        index = &*local;
    }
    std::vector<clang::Decl*> closure;
    for (auto* declaration : index->vagueLinkageDefinitions())
    {
        if (alreadyOffered.contains(declaration))
        {
            continue;
        }
        if (const auto* variable = llvm::dyn_cast<clang::VarDecl>(declaration);
            variable && varHasDynamicInitOrDestruction(*variable, context))
        {
            continue;
        }
        closure.push_back(declaration);
    }
    // AB0 S0 (T022): how often the deferred definitions are offered, and how many definitions in total.
    basic::PhaseCounters::add("cpp.offer.calls");
    basic::PhaseCounters::add("cpp.offer.decls", closure.size());
    for (auto* declaration : closure)
    {
        if (!generator.HandleTopLevelDecl(clang::DeclGroupRef(declaration)))
        {
            return false;
        }
    }
    return true;
}

bool offerVagueLinkageDefinitions(clang::CodeGenerator& generator, clang::ASTContext& context,
                                  const clang::Decl* alreadyOffered = nullptr, CppVagueLinkageIndex* index = nullptr)
{
    std::set<const clang::Decl*> offered;
    if (alreadyOffered != nullptr)
    {
        offered.insert(alreadyOffered);
    }
    return offerVagueLinkageDefinitions(generator, context, offered, index);
}

// EN: T13-005. The NativeSharp name of a function template specialization requested from NativeSharp, by its
//     canonical declaration. Only those specializations are imported, under those names (a single
//     specialization can be referenced both by explicit template arguments under a mangled name and
//     by deduced call under its primary template name).
// ES: T13-005. Los nombres NativeSharp de una especializacion de plantilla de funcion pedida desde NativeSharp,
//     por su declaracion canonica. Solo esas especializaciones se importan, con esos nombres.
using CppFunctionSpecializationNames = std::map<const clang::FunctionDecl*, std::vector<std::string>>;

void addFunctionSpecializationName(CppFunctionSpecializationNames& names, const clang::FunctionDecl* canonical,
                                   std::string name)
{
    auto& entries = names[canonical];
    if (std::find(entries.begin(), entries.end(), name) == entries.end())
    {
        entries.push_back(std::move(name));
    }
}

void collectSingleFreeFunction(const clang::FunctionDecl* function, clang::ASTContext& astContext,
                               clang::MangleContext& mangler,
                               const std::function<clang::CodeGenerator*()>& ensureGenerator,
                               std::set<const clang::FunctionDecl*>& seen, std::vector<CppFunctionDeclaration>& result,
                               const CppFunctionSpecializationNames* specializationNames = nullptr)
{
    const auto requested = function && specializationNames && function->getPrimaryTemplate()
                               ? specializationNames->find(function->getCanonicalDecl())
                               : CppFunctionSpecializationNames::const_iterator{};
    const bool specialization =
        specializationNames && function && function->getPrimaryTemplate() && requested != specializationNames->end();
    if (!function || function->isInvalidDecl() || function->isImplicit() || function->getDeclName().isEmpty() ||
        function->getDescribedFunctionTemplate() || function->isDependentContext() ||
        (function->getPrimaryTemplate() &&
         function->getTemplateSpecializationKind() != clang::TSK_ExplicitSpecialization && !specialization) ||
        !seen.insert(function->getCanonicalDecl()).second)
    {
        return;
    }

    // A C entity can be declared first without a prototype and later with
    // one. Clang has already checked the redeclarations for compatibility;
    // prefer the most recent declaration carrying its composite prototype.
    if (function->getLanguageLinkage() == clang::CLanguageLinkage)
    {
        const auto* latest = function->getMostRecentDecl();
        if (latest->getType()->getAs<clang::FunctionProtoType>())
        {
            function = latest;
        }
        else
        {
            for (const auto* redeclaration : function->redecls())
            {
                if (redeclaration->getType()->getAs<clang::FunctionProtoType>())
                {
                    function = redeclaration;
                    break;
                }
            }
        }
    }

    CppFunctionDeclaration value;
    value.clangUsr = declarationUsr(function);
    value.name = function->getNameAsString();
    value.qualifiedName = function->getQualifiedNameAsString();
    // T13-005: a requested specialization is named like a function of the template's namespace.
    // T13-005: una especializacion pedida se nombra como una funcion del namespace de la plantilla.
    std::optional<std::string> specializationNamespacePath;
    if (specialization)
    {
        const auto path = fullNamespacePath(function->getDeclContext());
        if (!path || requested->second.empty())
        {
            return;
        }
        specializationNamespacePath = *path;
        value.name = requested->second.front();
        value.qualifiedName = path->empty() ? value.name : *path + "::" + value.name;
        value.templateSpecialization = true;
    }
    // T10-002: the path through inline namespaces names the same function.
    else if (const auto path = fullNamespacePath(function->getDeclContext()); path && !path->empty())
    {
        const auto spelled = *path + "::" + value.name;
        if (spelled != value.qualifiedName)
        {
            value.alternateQualifiedNames.push_back(spelled);
        }
    }
    value.canonicalFunctionType = function->getType().getCanonicalType().getAsString();
    if (const auto* type = function->getType()->getAs<clang::FunctionType>())
    {
        value.callingConvention = clang::FunctionType::getNameForCallConv(type->getCallConv()).str();
    }
    switch (function->getLanguageLinkage())
    {
    case clang::CLanguageLinkage:
        value.languageLinkage = CppLanguageLinkage::C;
        break;
    case clang::CXXLanguageLinkage:
        value.languageLinkage = CppLanguageLinkage::Cpp;
        break;
    case clang::NoLanguageLinkage:
        value.languageLinkage = CppLanguageLinkage::None;
        break;
    }
    value.returnTypeSpelling = function->getReturnType().getAsString();
    value.canonicalReturnTypeSpelling = function->getReturnType().getCanonicalType().getAsString();
    value.returnType = describeType(function->getReturnType(), astContext);
    value.variadic = function->isVariadic();
    value.hasPrototype = function->getType()->getAs<clang::FunctionProtoType>() != nullptr;
    value.isDeleted = function->isDeleted(); // X1-03
    value.externalLinkage = function->isExternallyVisible();
    const auto* definition = function->getDefinition();
    // A C `static` definition in a header gives every translation unit its own copy, with or without
    // `inline`; both are imported the same way. Una definición C `static` en un encabezado da a cada
    // unidad de traducción su propia copia, con o sin `inline`; ambas se importan igual.
    value.isCStaticInlineDefinition = !astContext.getLangOpts().CPlusPlus && !value.externalLinkage && definition &&
                                      definition->getStorageClass() == clang::SC_Static && definition->hasBody();
    // EN: Item 6.2. A C99 `inline` or `extern inline` definition in the header (`inline int f(int x) {...}`) is
    //     not guaranteed to have an external definition in any library; NativeSharp emits its own copy under a
    //     private symbol, as for `static inline`.
    // ES: Item 6.2. Una definicion C99 `inline` o `extern inline` en el encabezado no tiene garantizada una
    //     definicion externa en ninguna biblioteca; NativeSharp emite su propia copia con un simbolo privado,
    //     como para `static inline`.
    if (!astContext.getLangOpts().CPlusPlus && value.externalLinkage && definition && definition->hasBody() &&
        definition->isInlineSpecified() && !function->hasAttr<clang::DLLImportAttr>())
    {
        value.isCStaticInlineDefinition = true;
        value.externalLinkage = false;
        value.languageLinkage = CppLanguageLinkage::None;
    }
    value.dllImport = function->hasAttr<clang::DLLImportAttr>();
    value.returnsTwice = function->hasAttr<clang::ReturnsTwiceAttr>();
    if (const auto* prototype = function->getType()->getAs<clang::FunctionProtoType>())
    {
        if (!clang::isUnresolvedExceptionSpec(prototype->getExceptionSpecType()))
        {
            value.isNonThrowing = prototype->isNothrow();
        }
    }
    for (const clang::ParmVarDecl* parameter : function->parameters())
    {
        CppFunctionParameter captured{parameter->getNameAsString(), parameter->getType().getAsString(),
                                      parameter->getType().getCanonicalType().getAsString(),
                                      describeType(parameter->getType(), astContext), parameter->hasDefaultArg()};
        captureDefaultArgument(*parameter, astContext, captured);
        // EN: Item 8.3. `__attribute__((nonnull))` on the parameter or on the function (all pointer parameters,
        //     or the listed ones) and the `_Nonnull` nullability of its type.
        // ES: Item 8.3. `__attribute__((nonnull))` en el parametro o en la funcion (todos los punteros, o los
        //     listados) y la nulabilidad `_Nonnull` de su tipo.
        if (parameter->getType()->isPointerType())
        {
            const auto nullability = parameter->getType()->getNullability();
            captured.nonNull = parameter->hasAttr<clang::NonNullAttr>() ||
                               (nullability && *nullability == clang::NullabilityKind::NonNull);
            for (const auto* attribute : function->specific_attrs<clang::NonNullAttr>())
            {
                if (attribute->args_size() == 0 || attribute->isNonNull(static_cast<unsigned>(value.parameters.size())))
                {
                    captured.nonNull = true;
                }
            }
        }
        if (const auto* size = parameter->getAttr<clang::PassObjectSizeAttr>())
        {
            captured.objectSizeMode = static_cast<std::uint8_t>(size->getType());
            captured.objectSizeDynamic = size->isDynamic();
        }
        value.parameters.push_back(std::move(captured));
    }
    // Item 15.6 / SI2: a C++ internal definition of the header (`static inline`, including a function template
    //     specialization such as `BaryEval`) is imported under its mangled name. / Una definicion interna C++ del
    //     encabezado (incluida una especializacion de plantilla) se importa con su nombre decorado.
    if (astContext.getLangOpts().CPlusPlus && !value.externalLinkage && definition && definition->hasBody() &&
        (definition->getTemplatedKind() == clang::FunctionDecl::TK_NonTemplate ||
         definition->getTemplatedKind() == clang::FunctionDecl::TK_FunctionTemplateSpecialization) &&
        !definition->isDependentContext() && mangler.shouldMangleDeclName(function))
    {
        llvm::SmallString<128> symbol;
        llvm::raw_svector_ostream stream(symbol);
        mangler.mangleName(clang::GlobalDecl(function), stream);
        value.externalSymbol = std::string(symbol.str());
        value.cppInternalDefinition = true;
    }
    if (value.externalLinkage)
    {
        clang::CodeGenerator* regcallGenerator =
            value.callingConvention == "regcall" && ensureGenerator ? ensureGenerator() : nullptr;
        if (value.callingConvention == "regcall" && regcallGenerator)
        {
            value.externalSymbol = regcallGenerator->GetMangledName(clang::GlobalDecl(function)).str();
        }
        else if (mangler.shouldMangleDeclName(function))
        {
            llvm::SmallString<128> symbol;
            llvm::raw_svector_ostream stream(symbol);
            mangler.mangleName(clang::GlobalDecl(function), stream);
            value.externalSymbol = std::string(symbol.str());
        }
        else
        {
            value.externalSymbol = value.name;
        }
        // The generator observes this exact C++ declaration, including its namespace
        // and overload. Do not select a different declaration by unqualified name.
        // EN: T19-036. A C++ `__vectorcall` function with a record value keeps Clang's plan; the backend
        //     checks its own vectorcall classification against it before declaring the import.
        // ES: T19-036. Una funcion C++ `__vectorcall` con un record por valor conserva el plan de Clang; el
        //     backend compara con el su propia clasificacion vectorcall antes de declarar la importacion.
        const bool plannedScalarConvention = abi_plan::cppPlannedScalarConventionId(value.callingConvention) != 0;
        // EN: T19-036. A vector value keeps Clang's plan too: NativeSharp's carrier is an ordinary struct, so the
        //     vector ABI of each position comes from the plan of this declaration.
        // ES: T19-036. Un valor vector tambien conserva el plan de Clang: el portador NativeSharp es un struct
        //     ordinario, asi que el ABI vectorial de cada posicion sale del plan de esta declaracion.
        // T19-004: a 128-bit integer too. / Tambien un entero de 128 bits.
        const auto planned = [&](clang::QualType type)
        {
            return type->isVectorType() ||
                   (type->isIntegerType() && !type->isEnumeralType() && astContext.getTypeSize(type) == 128);
        };
        const bool vectorValue =
            planned(function->getReturnType()) || std::any_of(function->param_begin(), function->param_end(),
                                                              [&](const auto* parameter)
                                                              {
                                                                  return planned(parameter->getType());
                                                              });
        if (astContext.getLangOpts().CPlusPlus && ensureGenerator &&
            (value.callingConvention == "regcall" || value.callingConvention == "sysv_abi" ||
             value.callingConvention == "vectorcall" || value.callingConvention == "preserve_none" ||
             plannedScalarConvention ||
             (vectorValue && (value.callingConvention == "cdecl" || value.callingConvention == "ms_abi"))) &&
            !value.variadic && value.hasPrototype && value.externalSymbol &&
            (function->getReturnType()->isVoidType() || !function->getReturnType()->isIncompleteType()) &&
            std::all_of(function->param_begin(), function->param_end(),
                        [](const auto* parameter)
                        {
                            return !parameter->getType()->isIncompleteType();
                        }) &&
            // T19-001: a `_Complex` value is a record too (its synthetic carrier). / Un valor `_Complex`
            //     tambien es un record (su portador sintetico).
            (value.callingConvention == "preserve_none" || plannedScalarConvention || vectorValue ||
             function->getReturnType()->isRecordType() || function->getReturnType()->isAnyComplexType() ||
             std::any_of(function->param_begin(), function->param_end(),
                         [](const auto* parameter)
                         {
                             return parameter->getType()->isRecordType() || parameter->getType()->isAnyComplexType();
                         })))
        {
            if (clang::CodeGenerator* generator = ensureGenerator())
            {
                std::string error;
                auto plan = abi_plan::copyPlan(*generator, *function, error);
                CppFunctionType signature;
                signature.returnType = value.returnType;
                for (const auto& parameter : value.parameters)
                {
                    signature.parameterTypes.push_back(parameter.type);
                }
                signature.callingConvention = value.callingConvention;
                signature.hasPrototype = value.hasPrototype;
                signature.variadic = value.variadic;
                // EN: T09-003. swiftcall and swiftasynccall keep only a checked scalar plan.
                // ES: T09-003. swiftcall y swiftasynccall solo conservan un plan escalar comprobado.
                if (plan && plan->symbol == *value.externalSymbol && plannedScalarConvention)
                {
                    // T19-028: or intel_ocl_bicc records in the Win64 form. / O records intel_ocl_bicc Win64.
                    if (abi_plan::isCppPlannedScalarConventionPlan(*plan, signature, *value.externalSymbol) ||
                        abi_plan::isIntelOclWin64RecordPlan(*plan, signature, *value.externalSymbol) ||
                        abi_plan::isSwiftRecordPlan(*plan, signature, *value.externalSymbol))
                    {
                        value.abiPlan = std::make_shared<const abi_plan::Plan>(std::move(*plan));
                    }
                }
                else if (plan && plan->symbol == *value.externalSymbol &&
                         (value.callingConvention != "preserve_none" ||
                          abi_plan::isPreserveNoneCppRecordRoundTrip(*plan, signature, *value.externalSymbol) ||
                          abi_plan::isPreserveNoneCppScalarPlan(*plan, signature, *value.externalSymbol) ||
                          abi_plan::isPreserveNoneCppScalarWithRecord(*plan, signature, *value.externalSymbol)))
                {
                    value.abiPlan = std::make_shared<const abi_plan::Plan>(std::move(*plan));
                }
            }
        }
    }
    const auto location = astContext.getSourceManager().getPresumedLoc(function->getLocation());
    if (location.isValid())
    {
        value.location = CppSourcePoint{pathFromUtf8(location.getFilename()), location.getLine(), location.getColumn()};
    }
    // EN: T19-006. One adapter per number of written arguments; the declaration itself then requires them all.
    // ES: T19-006. Un adaptador por cada numero de argumentos escritos; la declaracion exige entonces todos.
    const auto thunkStart = astContext.getLangOpts().CPlusPlus && value.externalSymbol && value.clangUsr &&
                                    !value.variadic && value.hasPrototype && value.callingConvention == "cdecl"
                                ? defaultArgumentThunkStart(value.parameters)
                                : std::nullopt;
    if (thunkStart)
    {
        for (std::size_t arity = *thunkStart; arity < value.parameters.size(); ++arity)
        {
            CppFunctionDeclaration thunk = value;
            thunk.parameters.resize(arity);
            thunk.externalSymbol = cppDefaultArgumentThunkSymbol("#function", *value.clangUsr, arity);
            thunk.clangUsr = cppDefaultArgumentThunkUsr(*value.clangUsr, arity);
            thunk.canonicalFunctionType = truncatedCanonicalFunctionType(*function, arity, astContext);
            thunk.languageLinkage = CppLanguageLinkage::Cpp;
            thunk.dllImport = false;
            thunk.isCStaticInlineDefinition = false;
            thunk.abiPlan.reset();
            result.push_back(std::move(thunk));
        }
        for (auto& parameter : value.parameters)
        {
            clearDefaultArgument(parameter);
        }
    }
    // EN: X2-05. A non-trivial C++ record by value (a copy constructor or destructor that is not trivial) cannot
    //     travel as bytes: the function is published as its by-value adapter, whose parameter is `const T&`; the
    //     adapter's call makes the copy and the callee destroys it, as C++ does.
    // ES: X2-05. Un record C++ no trivial por valor (constructor de copia o destructor no triviales) no puede
    //     viajar como bytes: la funcion se publica como su adaptador por valor, cuyo parametro es `const T&`; la
    //     llamada del adaptador hace la copia y el llamado la destruye, como C++.
    if (astContext.getLangOpts().CPlusPlus && value.externalSymbol && value.clangUsr && !value.variadic &&
        value.hasPrototype && value.callingConvention == "cdecl" && !thunkStart &&
        !cppReturnNeedsInPlaceConstruction(function->getReturnType()) &&
        std::any_of(function->param_begin(), function->param_end(),
                    [](const clang::ParmVarDecl* parameter)
                    {
                        return cppNonTrivialRecordValue(parameter->getType());
                    }))
    {
        // EN: X2-05. On the Microsoft x64 ABI a record that cannot travel in registers is passed as the address
        //     of the caller's temporary, which the callee destroys: a prvalue argument is constructed there and
        //     the original function is called directly (no copy or move, as C++). / En la ABI Microsoft x64 un
        //     record que no viaja en registros se pasa como la direccion del temporal del llamador, que destruye
        //     el llamado: un prvalue se construye ahi y se llama directamente a la funcion original.
        const auto& target = astContext.getTargetInfo();
        bool direct = target.getCXXABI().isMicrosoft() && target.getTriple().getArch() == llvm::Triple::x86_64;
        std::vector<clang::QualType> parameterTypes;
        for (std::size_t index = 0; index < function->getNumParams(); ++index)
        {
            auto type = function->getParamDecl(static_cast<unsigned>(index))->getType();
            if (cppNonTrivialRecordValue(type))
            {
                const auto* record = type->getAsCXXRecordDecl();
                if (record->canPassInRegisters() || !record->isParamDestroyedInCallee())
                {
                    direct = false;
                }
                type = cppByValueAdapterType(astContext, type);
                auto& parameter = value.parameters[index];
                parameter.typeSpelling = type.getAsString();
                parameter.canonicalTypeSpelling = type.getCanonicalType().getAsString();
                parameter.type = describeType(type, astContext);
                parameter.cppByValueRecord = true;
            }
            parameterTypes.push_back(type);
        }
        if (direct)
        {
            value.cppByValueDirectSymbol = *value.externalSymbol;
            value.cppByValueDirectDllImport = value.dllImport;
        }
        else
        {
            for (auto& parameter : value.parameters)
            {
                parameter.cppByValueRecord = false;
            }
        }
        clang::FunctionProtoType::ExtProtoInfo info;
        if (const auto* prototype = function->getType()->getAs<clang::FunctionProtoType>())
        {
            info.ExceptionSpec = prototype->getExtProtoInfo().ExceptionSpec;
        }
        value.canonicalFunctionType = astContext.getFunctionType(function->getReturnType(), parameterTypes, info)
                                          .getCanonicalType()
                                          .getAsString();
        value.externalSymbol = cppByValueThunkSymbol(*value.clangUsr);
        value.clangUsr = *value.clangUsr + "@nsc-byvalue";
        value.languageLinkage = CppLanguageLinkage::Cpp;
        value.dllImport = false;
        value.abiPlan.reset();
    }
    // EN: X2-05. A non-trivial record returned by value is constructed by the callee in storage the caller gives:
    //     the function is published as its in-place adapter `T* a(T* self, ...)`, which constructs `f(...)` at
    //     self (guaranteed elision, no copy or move) and returns self, as a constructor adapter. NativeSharp then
    //     constructs a local with it, which registers its destructor only after the call returns.
    // ES: X2-05. Un record no trivial devuelto por valor lo construye el llamado en el almacenamiento que da el
    //     llamador: la funcion se publica como su adaptador en sitio, que construye `f(...)` en self (elision
    //     garantizada, sin copia ni movimiento) y devuelve self, como un adaptador de constructor.
    if (astContext.getLangOpts().CPlusPlus && value.externalSymbol && value.clangUsr && !value.variadic &&
        value.hasPrototype && value.callingConvention == "cdecl" && !thunkStart &&
        cppReturnNeedsInPlaceConstruction(function->getReturnType()))
    {
        std::vector<clang::QualType> parameterTypes;
        for (std::size_t index = 0; index < function->getNumParams(); ++index)
        {
            auto type = function->getParamDecl(static_cast<unsigned>(index))->getType();
            if (cppNonTrivialRecordValue(type))
            {
                type = cppByValueAdapterType(astContext, type);
                auto& parameter = value.parameters[index];
                parameter.typeSpelling = type.getAsString();
                parameter.canonicalTypeSpelling = type.getCanonicalType().getAsString();
                parameter.type = describeType(type, astContext);
            }
            parameterTypes.push_back(type);
        }
        clang::FunctionProtoType::ExtProtoInfo info;
        if (const auto* prototype = function->getType()->getAs<clang::FunctionProtoType>())
        {
            info.ExceptionSpec = prototype->getExtProtoInfo().ExceptionSpec;
        }
        value.canonicalFunctionType = astContext.getFunctionType(function->getReturnType(), parameterTypes, info)
                                          .getCanonicalType()
                                          .getAsString();
        value.externalSymbol = cppReturnThunkSymbol(*value.clangUsr);
        value.clangUsr = *value.clangUsr + "@nsc-return";
        value.languageLinkage = CppLanguageLinkage::Cpp;
        value.dllImport = false;
        value.abiPlan.reset();
        value.cppFactoryResult = true;
    }
    if (specialization && specializationNamespacePath && requested->second.size() > 1)
    {
        for (std::size_t nameIndex = 1; nameIndex < requested->second.size(); ++nameIndex)
        {
            CppFunctionDeclaration alias = value;
            alias.name = requested->second[nameIndex];
            alias.qualifiedName =
                specializationNamespacePath->empty() ? alias.name : *specializationNamespacePath + "::" + alias.name;
            result.push_back(std::move(alias));
        }
    }
    result.push_back(std::move(value));
}

void collectFreeFunctions(const clang::DeclContext& context, clang::ASTContext& astContext,
                          clang::MangleContext& mangler, const std::function<clang::CodeGenerator*()>& ensureGenerator,
                          std::set<const clang::FunctionDecl*>& seen, std::vector<CppFunctionDeclaration>& result,
                          const CppFunctionSpecializationNames* specializationNames = nullptr)
{
    const auto collect = [&](const clang::FunctionDecl* function)
    {
        collectSingleFreeFunction(function, astContext, mangler, ensureGenerator, seen, result, specializationNames);
    };
    for (const clang::Decl* declaration : context.decls())
    {
        if (const auto* nested = llvm::dyn_cast<clang::NamespaceDecl>(declaration))
        {
            collectFreeFunctions(*nested, astContext, mangler, ensureGenerator, seen, result, specializationNames);
            continue;
        }
        if (const auto* linkage = llvm::dyn_cast<clang::LinkageSpecDecl>(declaration))
        {
            collectFreeFunctions(*linkage, astContext, mangler, ensureGenerator, seen, result, specializationNames);
            continue;
        }
        if (const auto* functionTemplate = llvm::dyn_cast<clang::FunctionTemplateDecl>(declaration))
        {
            if (specializationNames)
            {
                for (const auto* specialization : functionTemplate->specializations())
                {
                    if (specializationNames->contains(specialization->getCanonicalDecl()))
                    {
                        collect(specialization);
                    }
                }
            }
            continue;
        }
        // EN: Item 9.5. A friend function defined inside a class (`friend int dot(const FP&, const FP&) {...}`)
        //     belongs to the enclosing namespace but only argument-dependent lookup finds it in C++; NativeSharp
        //     imports it as a free function of that namespace.
        // ES: Item 9.5. Una funcion friend definida dentro de una clase pertenece al namespace que la rodea pero en
        //     C++ solo la encuentra la busqueda dependiente de argumentos; NativeSharp la importa como funcion libre
        //     de ese namespace.
        if (const auto* record = llvm::dyn_cast<clang::CXXRecordDecl>(declaration);
            record && record->isThisDeclarationADefinition() && !record->isDependentContext())
        {
            for (const auto* friendDeclaration : record->friends())
            {
                if (const auto* function =
                        llvm::dyn_cast_or_null<clang::FunctionDecl>(friendDeclaration->getFriendDecl());
                    function && function->doesThisDeclarationHaveABody() && !function->isDependentContext())
                {
                    collect(function);
                }
            }
        }
        // OM1: a member function defined outside its class (`T T::f() const { ... }` in a header) lies in the
        //     namespace's lexical context, but it is a member, not a free function: its record publishes it
        //     (methods, member operator adapters). Collected here it was a second declaration with the member's
        //     USR and its real symbol, which conflicted with the record's adapter.
        if (llvm::isa<clang::CXXMethodDecl>(declaration))
        {
            continue;
        }
        collect(llvm::dyn_cast<clang::FunctionDecl>(declaration));
    }
}

// EN: T12-004. A public member operator of a C++ record is imported as the free operator NativeSharp
//     operator lookup consults (T10-016): its first operand is the object, by const reference for a const
//     operator. The call goes through a Clang adapter, a free function whose body calls the member on that
//     operand, so overload selection, this and the result follow Clang. The operator belongs to the innermost
//     namespace of its record, where argument-dependent lookup finds it.
// ES: T12-004. Un operador miembro publico de un record C++ se importa como el operador libre que consulta la
//     busqueda de operadores de NativeSharp (T10-016): su primer operando es el objeto, por referencia const
//     si el operador es const. La llamada pasa por un adaptador de Clang, una funcion libre cuyo cuerpo llama
//     al miembro sobre ese operando, asi que la seleccion de sobrecarga, this y el resultado siguen a Clang.
//     El operador pertenece al namespace mas interno de su record, donde lo encuentra la busqueda dependiente
//     de argumentos.
// EN: X2. An operator a derived record inherits takes its base by reference (`bool operator==(const B&)`); for the
//     derived record it is published taking the derived record there (`D == D`), and its adapter passes that
//     operand to the base as Clang converts it (base offset included).
// ES: X2. Un operador heredado toma su base por referencia; para el record derivado se publica tomando el derivado
//     ahi, y su adaptador pasa ese operando a la base como lo convierte Clang.
clang::QualType inheritedOperand(clang::QualType type, const clang::CXXRecordDecl& owner,
                                 const clang::CXXRecordDecl& derived, clang::ASTContext& astContext)
{
    if (&owner == &derived || !type->isReferenceType())
    {
        return type;
    }
    const auto pointee = type->getPointeeType();
    if (pointee->getAsCXXRecordDecl() == nullptr ||
        pointee->getAsCXXRecordDecl()->getCanonicalDecl() != owner.getCanonicalDecl())
    {
        return type;
    }
    auto replaced = astContext.getQualifiedType(astContext.getCanonicalTagType(&derived), pointee.getQualifiers());
    return type->isLValueReferenceType() ? astContext.getLValueReferenceType(replaced)
                                         : astContext.getRValueReferenceType(replaced);
}

void collectMemberOperators(const clang::DeclContext& context, clang::ASTContext& astContext,
                            std::vector<CppFunctionDeclaration>& result, clang::Sema* sema = nullptr)
{
    // X2: the implicit specializations of a class template (an iterator such as std::array's
    //     `_Array_iterator<int, 4>`) have member operators too; they hang from their template, not from the
    //     namespace. / Las especializaciones implicitas de una plantilla de clase tambien tienen operadores.
    std::vector<const clang::CXXRecordDecl*> records;
    for (const clang::Decl* declaration : context.decls())
    {
        if (llvm::isa<clang::NamespaceDecl>(declaration) || llvm::isa<clang::LinkageSpecDecl>(declaration) ||
            llvm::isa<clang::ExportDecl>(declaration))
        {
            collectMemberOperators(*llvm::cast<clang::DeclContext>(declaration), astContext, result, sema);
            continue;
        }
        if (const auto* classTemplate = llvm::dyn_cast<clang::ClassTemplateDecl>(declaration))
        {
            for (const auto* specialization : classTemplate->specializations())
            {
                records.push_back(specialization);
            }
            continue;
        }
        if (const auto* record = llvm::dyn_cast<clang::CXXRecordDecl>(declaration))
        {
            records.push_back(record);
        }
    }
    for (const clang::CXXRecordDecl* record : records)
    {
        if (!record || !record->isThisDeclarationADefinition() || !record->isCompleteDefinition() ||
            record->isDependentContext() || record->isLambda() || !record->getIdentifier() ||
            !record->isExternallyVisible())
        {
            continue;
        }
        collectMemberOperators(*record, astContext, result, sema);
        const auto recordUsr = declarationUsr(record);
        const auto* enclosing = record->getEnclosingNamespaceContext();
        const auto path = enclosing ? fullNamespacePath(enclosing) : std::nullopt;
        if (!recordUsr || !path)
        {
            continue;
        }
        // EN: X2-05. The assignment operators C++ selects for a non-trivial record from an rvalue and from a const
        //     lvalue (special member lookup, implicit ones included); `o = make()` and `o = p` call them through
        //     their member adapters, and a deleted or inaccessible one is not published.
        // ES: X2-05. Los operadores de asignacion que C++ selecciona para un record no trivial desde un rvalue y desde
        //     un lvalue const (busqueda de miembros especiales, implicitos incluidos); `o = make()` y `o = p` los
        //     llaman por sus adaptadores de miembro, y uno borrado o inaccesible no se publica.
        const clang::CXXMethodDecl* moveAssignment = nullptr;
        const clang::CXXMethodDecl* copyAssignment = nullptr;
        if (sema && cppNonTrivialRecordValue(astContext.getCanonicalTagType(record)))
        {
            auto* mutableRecord = const_cast<clang::CXXRecordDecl*>(record);
            sema->ForceDeclarationOfImplicitMembers(mutableRecord);
            moveAssignment = sema->LookupMovingAssignment(mutableRecord, 0, false, 0);
            copyAssignment = sema->LookupCopyingAssignment(mutableRecord, clang::Qualifiers::Const, false, 0);
        }
        // EN: X2. The operators a base declares are the derived record's too (C++ finds them by member lookup),
        //     unless the derived record or a nearer base declares the same operator, which hides them. Their
        //     adapter calls them on the derived object, converted to the base as Clang does.
        // ES: X2. Los operadores de una base tambien son del record derivado, salvo que uno mas derivado declare el
        //     mismo operador y los oculte. Su adaptador los llama sobre el objeto derivado.
        std::vector<const clang::CXXMethodDecl*> operatorMethods(record->method_begin(), record->method_end());
        {
            std::set<clang::OverloadedOperatorKind> hidden;
            for (const auto* method : record->methods())
            {
                if (method->isOverloadedOperator())
                {
                    hidden.insert(method->getOverloadedOperator());
                }
            }
            std::vector<const clang::CXXRecordDecl*> bases;
            const auto pushBases = [&](const clang::CXXRecordDecl& derived)
            {
                for (const auto& base : derived.bases())
                {
                    if (const auto* baseRecord = base.getType()->getAsCXXRecordDecl();
                        baseRecord && baseRecord->isCompleteDefinition() &&
                        base.getAccessSpecifier() == clang::AS_public)
                    {
                        bases.push_back(baseRecord);
                    }
                }
            };
            pushBases(*record);
            for (std::size_t index = 0; index < bases.size(); ++index)
            {
                std::set<clang::OverloadedOperatorKind> declared;
                for (const auto* method : bases[index]->methods())
                {
                    if (method->isOverloadedOperator() && method->getOverloadedOperator() != clang::OO_Equal &&
                        !hidden.contains(method->getOverloadedOperator()))
                    {
                        operatorMethods.push_back(method);
                        declared.insert(method->getOverloadedOperator());
                    }
                }
                hidden.insert(declared.begin(), declared.end());
                pushBases(*bases[index]);
            }
        }
        // EN: X2. The instantiated specializations of the record's public operator member function templates (GLM's
        //     `template<typename U> vec& operator+=(vec<3, U, Q> const&)`, deduced for `a += b`) are operators of the
        //     record like the declared ones, published through the same adapter.
        // ES: X2. Las especializaciones instanciadas de las plantillas de funcion miembro operador publicas del
        //     record son operadores del record como los declarados, publicados por el mismo adaptador.
        for (const auto* member : record->decls())
        {
            if (const auto* memberTemplate = llvm::dyn_cast<clang::FunctionTemplateDecl>(member);
                memberTemplate && memberTemplate->getAccess() == clang::AS_public)
            {
                for (const auto* specialization : memberTemplate->specializations())
                {
                    if (const auto* method = llvm::dyn_cast<clang::CXXMethodDecl>(specialization);
                        method && method->isOverloadedOperator() && !method->isStatic() && !method->isInvalidDecl() &&
                        // Only an instantiated one: a deduction that lost the partial ordering leaves a
                        // declaration without a body. / Solo una instanciada.
                        method->isDefined() &&
                        std::find(operatorMethods.begin(), operatorMethods.end(), method) == operatorMethods.end())
                    {
                        operatorMethods.push_back(method);
                    }
                }
            }
        }
        // TA1: the assignment C++ selects may be a specialization of an operator= template (std::unique_ptr's
        //     `template <...> unique_ptr& operator=(unique_ptr&&)`), which is neither among the record's methods
        //     nor yet instantiated; it is published like a declared one, and Clang instantiates it in the adapter.
        for (const auto* selected : {moveAssignment, copyAssignment})
        {
            if (selected && selected->getPrimaryTemplate() &&
                std::find(operatorMethods.begin(), operatorMethods.end(), selected) == operatorMethods.end())
            {
                operatorMethods.push_back(selected);
            }
        }
        // EN: X2. In C++20 `a != b` is rewritten as `!(a == b)` when no `!=` is declared (std iterators declare
        //     only `==`); such an `==` also publishes a `!=` whose adapter negates it.
        // ES: X2. En C++20 `a != b` se reescribe como `!(a == b)` si no se declara `!=`; ese `==` tambien publica un
        //     `!=` cuyo adaptador lo niega.
        const bool rewriteInequality =
            astContext.getLangOpts().CPlusPlus20 &&
            std::none_of(operatorMethods.begin(), operatorMethods.end(),
                         [](const clang::CXXMethodDecl* method)
                         {
                             return method->getOverloadedOperator() == clang::OO_ExclaimEqual;
                         });
        // EN: X2. The instantiated specializations of the record's public instance member function templates
        //     (`m.add(40)` deduced `add<int>`): free declarations taking the object first, called through the
        //     member adapter, which NativeSharp imports as extension methods of the record.
        // ES: X2. Las especializaciones instanciadas de las plantillas de funcion miembro de instancia publicas
        //     del record: declaraciones libres que toman el objeto primero, llamadas por el adaptador de miembro.
        for (const auto* member : record->decls())
        {
            const auto* memberTemplate = llvm::dyn_cast<clang::FunctionTemplateDecl>(member);
            if (!memberTemplate || memberTemplate->getAccess() != clang::AS_public)
            {
                continue;
            }
            for (const auto* specialization : memberTemplate->specializations())
            {
                const auto* method = llvm::dyn_cast<clang::CXXMethodDecl>(specialization);
                // EN: X2. A static one is called directly by its symbol (Clang emits the vague-linkage
                //     instantiation, T13-011), as a static extension of this record only.
                // ES: X2. Una estatica se llama directamente por su simbolo, como extension estatica de este
                //     record solamente.
                if (method && method->isStatic() && method->isDefined() && !method->isInvalidDecl() &&
                    !method->isConsteval() && !method->isVariadic() && !method->isOverloadedOperator() &&
                    !cppNonTrivialRecordValue(method->getReturnType()))
                {
                    const auto methodUsr = declarationUsr(method);
                    if (!methodUsr)
                    {
                        continue;
                    }
                    std::unique_ptr<clang::MangleContext> mangler(createSessionMangleContext(astContext));
                    llvm::SmallString<128> symbol;
                    llvm::raw_svector_ostream stream(symbol);
                    mangler->mangleName(clang::GlobalDecl(method), stream);
                    CppFunctionDeclaration value;
                    value.clangUsr = *methodUsr + "#member-template";
                    value.name = method->getNameAsString();
                    value.qualifiedName = path->empty() ? value.name : *path + "::" + value.name;
                    value.canonicalFunctionType = method->getType().getCanonicalType().getAsString();
                    value.callingConvention = "cdecl";
                    value.languageLinkage = CppLanguageLinkage::Cpp;
                    value.returnTypeSpelling = method->getReturnType().getAsString();
                    value.canonicalReturnTypeSpelling = method->getReturnType().getCanonicalType().getAsString();
                    value.returnType = describeType(method->getReturnType(), astContext);
                    value.hasPrototype = true;
                    value.externalLinkage = true;
                    for (const clang::ParmVarDecl* parameter : method->parameters())
                    {
                        value.parameters.push_back(
                            CppFunctionParameter{parameter->getNameAsString(), parameter->getType().getAsString(),
                                                 parameter->getType().getCanonicalType().getAsString(),
                                                 describeType(parameter->getType(), astContext), false});
                    }
                    value.externalSymbol = std::string(symbol.str());
                    value.cppMemberTemplate = true;
                    value.cppMemberTemplateOwnerUsr = *recordUsr;
                    result.push_back(std::move(value));
                    continue;
                }
                if (!method || method->isStatic() || !method->isDefined() || method->isInvalidDecl() ||
                    method->isConsteval() || llvm::isa<clang::CXXConstructorDecl>(method) ||
                    llvm::isa<clang::CXXDestructorDecl>(method) || method->isVariadic() ||
                    method->isOverloadedOperator() || llvm::isa<clang::CXXConversionDecl>(method) ||
                    method->getRefQualifier() != clang::RQ_None || method->isVolatile())
                {
                    continue;
                }
                const auto methodUsr = declarationUsr(method);
                if (!methodUsr)
                {
                    continue;
                }
                clang::QualType self = astContext.getCanonicalTagType(record);
                if (method->isConst())
                {
                    self.addConst();
                }
                self = astContext.getLValueReferenceType(self);
                std::vector<clang::QualType> parameterTypes{self};
                for (const auto* parameter : method->parameters())
                {
                    parameterTypes.push_back(parameter->getType());
                }
                const auto functionType = astContext.getFunctionType(method->getReturnType(), parameterTypes,
                                                                     clang::FunctionProtoType::ExtProtoInfo{});
                CppFunctionDeclaration value;
                value.clangUsr = *methodUsr + "#member-template";
                value.name = method->getNameAsString();
                value.qualifiedName = path->empty() ? value.name : *path + "::" + value.name;
                value.canonicalFunctionType = functionType.getCanonicalType().getAsString();
                value.callingConvention = "cdecl";
                value.languageLinkage = CppLanguageLinkage::Cpp;
                value.returnTypeSpelling = method->getReturnType().getAsString();
                value.canonicalReturnTypeSpelling = method->getReturnType().getCanonicalType().getAsString();
                value.returnType = describeType(method->getReturnType(), astContext);
                value.hasPrototype = true;
                value.externalLinkage = true;
                value.parameters.push_back(CppFunctionParameter{"self", self.getAsString(),
                                                                self.getCanonicalType().getAsString(),
                                                                describeType(self, astContext), false});
                for (const clang::ParmVarDecl* parameter : method->parameters())
                {
                    value.parameters.push_back(
                        CppFunctionParameter{parameter->getNameAsString(), parameter->getType().getAsString(),
                                             parameter->getType().getCanonicalType().getAsString(),
                                             describeType(parameter->getType(), astContext), false});
                }
                value.cppFactoryResult = cppReturnNeedsInPlaceConstruction(method->getReturnType());
                value.externalSymbol =
                    cppMemberOperatorSymbol(*recordUsr, *methodUsr + (value.cppFactoryResult ? "#factory" : ""));
                value.cppMemberTemplate = true;
                const auto location = astContext.getSourceManager().getPresumedLoc(method->getLocation());
                if (location.isValid())
                {
                    value.location =
                        CppSourcePoint{pathFromUtf8(location.getFilename()), location.getLine(), location.getColumn()};
                }
                result.push_back(std::move(value));
            }
        }
        for (const clang::CXXMethodDecl* method : operatorMethods)
        {
            // EN: BA1. A user-declared public `operator=(Other)` taking a different type (`btInverseDynamics::vec3`'s
            //     `operator=(const btVector3&)`) is published through the same assignment adapter as copy/move
            //     assignment so `v = rhs` can invoke it.
            // ES: BA1. Un `operator=(Otro)` publico declarado por el usuario con otro tipo se publica con el mismo
            //     adaptador de asignacion que copia/movimiento.
            const bool customAssignment = method->getOverloadedOperator() == clang::OO_Equal && !method->isImplicit() &&
                                          !method->isCopyAssignmentOperator() && !method->isMoveAssignmentOperator() &&
                                          method->getNumParams() == 1;
            const bool assignment = method == moveAssignment || method == copyAssignment || customAssignment;
            if (!method->isOverloadedOperator() || method->isStatic() ||
                (method->isDeleted() && method != moveAssignment && method != copyAssignment) ||
                (method->isImplicit() && !assignment) ||
                (method->getAccess() != clang::AS_public && method != moveAssignment && method != copyAssignment) ||
                method->isVariadic() || method->getDescribedFunctionTemplate() || method->isDependentContext() ||
                method->getRefQualifier() != clang::RQ_None || method->isVolatile() ||
                llvm::isa<clang::CXXConversionDecl>(method))
            {
                continue;
            }
            switch (assignment ? clang::OO_None : method->getOverloadedOperator())
            {
            // X2-08: `operator()` has an adapter too, called as `o(args)`. / `operator()` tambien tiene adaptador.
            case clang::OO_Equal:
            case clang::OO_Subscript:
            case clang::OO_ArrowStar:
            case clang::OO_New:
            case clang::OO_Delete:
            case clang::OO_Array_New:
            case clang::OO_Array_Delete:
            case clang::OO_Coawait:
                continue;
            default:
                break;
            }
            const auto methodUsr = declarationUsr(method);
            if (!methodUsr)
            {
                continue;
            }
            clang::QualType self = astContext.getCanonicalTagType(record);
            if (method->isConst())
            {
                self.addConst();
            }
            self = astContext.getLValueReferenceType(self);
            std::vector<clang::QualType> parameterTypes{self};
            for (const auto* parameter : method->parameters())
            {
                parameterTypes.push_back(
                    inheritedOperand(parameter->getType(), *method->getParent(), *record, astContext));
            }
            const auto* prototype = method->getType()->getAs<clang::FunctionProtoType>();
            clang::FunctionProtoType::ExtProtoInfo info;
            if (prototype)
            {
                info.ExceptionSpec = prototype->getExtProtoInfo().ExceptionSpec;
            }
            const auto functionType = astContext.getFunctionType(method->getReturnType(), parameterTypes, info);
            CppFunctionDeclaration value;
            // X2: an inherited operator is a declaration of the derived record, not the base's one (lookup groups
            //     declarations by USR). / Un operador heredado es una declaracion del record derivado.
            value.clangUsr = method->getParent() == record ? *methodUsr : *methodUsr + "#inherited@" + *recordUsr;
            value.name = method->getNameAsString();
            value.qualifiedName = path->empty() ? value.name : *path + "::" + value.name;
            value.canonicalFunctionType = functionType.getCanonicalType().getAsString();
            value.callingConvention = "cdecl";
            value.languageLinkage = CppLanguageLinkage::Cpp;
            // Preserve deleted assignments as non-callable candidates: C++ resolves an overload
            // before checking deletion, so skipping it could incorrectly select a copy instead.
            value.isDeleted = method->isDeleted();
            value.cppInaccessibleAssignment = assignment && method->getAccess() != clang::AS_public;
            value.returnTypeSpelling = method->getReturnType().getAsString();
            value.canonicalReturnTypeSpelling = method->getReturnType().getCanonicalType().getAsString();
            value.returnType = describeType(method->getReturnType(), astContext);
            value.variadic = false;
            value.hasPrototype = true;
            value.externalLinkage = true;
            value.dllImport = false;
            if (prototype && !clang::isUnresolvedExceptionSpec(prototype->getExceptionSpecType()))
            {
                value.isNonThrowing = prototype->isNothrow();
            }
            value.parameters.push_back(CppFunctionParameter{"self", self.getAsString(),
                                                            self.getCanonicalType().getAsString(),
                                                            describeType(self, astContext), false});
            for (const clang::ParmVarDecl* parameter : method->parameters())
            {
                const auto operand = inheritedOperand(parameter->getType(), *method->getParent(), *record, astContext);
                CppFunctionParameter captured{parameter->getNameAsString(), operand.getAsString(),
                                              operand.getCanonicalType().getAsString(),
                                              describeType(operand, astContext), parameter->hasDefaultArg()};
                captureDefaultArgument(*parameter, astContext, captured);
                value.parameters.push_back(std::move(captured));
            }
            value.externalSymbol = cppMemberOperatorSymbol(*recordUsr, *methodUsr);
            // X2-05: a non-trivial record result: the adapter returns the prvalue, constructed at the caller's storage
            //     (first hidden pointer), as a factory's in-place adapter is. / Un resultado record no trivial: el
            //     adaptador devuelve el prvalue, construido en el almacenamiento del llamador, como una fabrica.
            if (cppNonTrivialRecordValue(method->getReturnType()))
            {
                value.cppFactoryResult = true;
            }
            const auto location = astContext.getSourceManager().getPresumedLoc(method->getLocation());
            if (location.isValid())
            {
                value.location =
                    CppSourcePoint{pathFromUtf8(location.getFilename()), location.getLine(), location.getColumn()};
            }
            if (rewriteInequality && method->getOverloadedOperator() == clang::OO_EqualEqual &&
                method->getNumParams() == 1 && method->getReturnType()->isBooleanType())
            {
                CppFunctionDeclaration inequality = value;
                inequality.clangUsr = *value.clangUsr + "#rewritten-ne";
                inequality.name = "operator!=";
                inequality.qualifiedName = path->empty() ? inequality.name : *path + "::" + inequality.name;
                inequality.externalSymbol = cppMemberOperatorSymbol(*recordUsr, *methodUsr + "#rewritten-ne");
                result.push_back(std::move(inequality));
            }
            result.push_back(std::move(value));
        }
    }
}

// T13-022, T14-002: the scalar value Clang's constant evaluator gives a const, constant-initialized variable.
// T13-022, T14-002: el valor escalar que da el evaluador de Clang a una variable const de inicializacion constante.
std::optional<CppConstantValue> evaluateScalarConstant(const clang::VarDecl& variable, clang::ASTContext& astContext)
{
    if (!variable.getType().isConstQualified() || variable.getType().isVolatileQualified() || variable.isInvalidDecl())
    {
        return std::nullopt;
    }
    const auto* definition = variable.getDefinition() ? variable.getDefinition() : &variable;
    const auto type = definition->getType().getCanonicalType().getUnqualifiedType();
    const clang::APValue* evaluated =
        definition->hasInit() && !type->isDependentType() && definition->hasConstantInitialization()
            ? definition->evaluateValue()
            : nullptr;
    if (evaluated && evaluated->isInt() && type->isIntegralOrEnumerationType() && astContext.getTypeSize(type) <= 64)
    {
        CppConstantValue constant;
        const auto& integer = evaluated->getInt();
        if (type->isBooleanType())
        {
            constant.kind = CppConstantValue::Kind::Boolean;
            constant.boolean = integer.getBoolValue();
        }
        else
        {
            constant.integerBits =
                integer.isSigned() ? static_cast<std::uint64_t>(integer.getExtValue()) : integer.getZExtValue();
        }
        return constant;
    }
    if (evaluated && evaluated->isFloat() && type->isRealFloatingType() && astContext.getTypeSize(type) <= 64)
    {
        CppConstantValue constant;
        constant.kind = CppConstantValue::Kind::Floating;
        constant.floating = evaluated->getFloat().convertToDouble();
        return constant;
    }
    return std::nullopt;
}

void collectGlobals(const clang::DeclContext& context, clang::ASTContext& astContext, clang::MangleContext& mangler,
                    std::set<const clang::VarDecl*>& seen, std::vector<CppGlobalDeclaration>& result);

// EN: T19-005. The names a namespace alias, a using-directive (also of the global namespace) or a
//     using-declaration give a C++ global, as addAlternateFunctionNames does for functions. Each name is one
//     more declaration of the same storage (same symbol and USR), so NativeSharp finds `counter` after
//     `using T::counter;` and `A.counter` after `namespace A = T;`. A name the scope declares itself is kept.
// ES: T19-005. Los nombres que un alias de namespace, una directiva using (tambien del namespace global) o una
//     declaracion using dan a una global C++, como addAlternateFunctionNames para las funciones. Cada nombre es
//     una declaracion mas del mismo almacenamiento (mismo simbolo y USR), asi que NativeSharp encuentra
//     `counter` despues de `using T::counter;` y `A.counter` despues de `namespace A = T;`. Se conserva el nombre
//     que el ambito declara el mismo.
void addAlternateGlobalNames(clang::ASTContext& context, std::vector<CppGlobalDeclaration>& globals,
                             const std::vector<std::pair<std::string, const clang::NamespaceDecl*>>& macroAliases = {})
{
    std::vector<std::pair<std::string, std::string>> aliases;    // alias path, target path
    std::vector<std::pair<std::string, std::string>> directives; // namespace path, nominated path
    std::vector<std::pair<std::string, std::string>> shadows;    // target USR, alternate qualified name
    std::function<void(const clang::DeclContext&)> visit = [&](const clang::DeclContext& scope)
    {
        for (const auto* declaration : scope.decls())
        {
            if (const auto* alias = llvm::dyn_cast<clang::NamespaceAliasDecl>(declaration))
            {
                const auto* target = alias->getNamespace();
                const auto here = fullNamespacePath(alias->getDeclContext());
                const auto there = target ? fullNamespacePath(target) : std::nullopt;
                if (here && there && !there->empty())
                {
                    aliases.emplace_back((here->empty() ? "" : *here + "::") + alias->getNameAsString(), *there);
                }
            }
            else if (const auto* directive = llvm::dyn_cast<clang::UsingDirectiveDecl>(declaration))
            {
                const auto* nominated = directive->getNominatedNamespace();
                const auto here = fullNamespacePath(directive->getDeclContext());
                const auto there = nominated ? fullNamespacePath(nominated) : std::nullopt;
                if (here && there && !there->empty() && *here != *there)
                {
                    directives.emplace_back(*here, *there);
                }
            }
            else if (const auto* shadow = llvm::dyn_cast<clang::UsingShadowDecl>(declaration))
            {
                const auto* variable = llvm::dyn_cast<clang::VarDecl>(shadow->getTargetDecl());
                const auto here = fullNamespacePath(shadow->getDeclContext());
                const auto usr = variable ? declarationUsr(variable) : std::nullopt;
                if (variable && here && usr)
                {
                    shadows.emplace_back(*usr, (here->empty() ? "" : *here + "::") + variable->getNameAsString());
                }
            }
            else if (const auto* nested = llvm::dyn_cast<clang::NamespaceDecl>(declaration))
            {
                if (!nested->isAnonymousNamespace())
                {
                    visit(*nested);
                }
            }
            else if (const auto* linkage = llvm::dyn_cast<clang::LinkageSpecDecl>(declaration))
            {
                visit(*linkage);
            }
        }
    };
    visit(*context.getTranslationUnitDecl());
    // NM3: a macro alias names the globals of its namespace. / Un alias de macro nombra los globales del namespace.
    for (const auto& [name, target] : macroAliases)
    {
        if (const auto there = target ? fullNamespacePath(target) : std::nullopt; there && !there->empty())
        {
            aliases.emplace_back(name, *there);
        }
    }
    if (aliases.empty() && shadows.empty() && directives.empty())
    {
        return;
    }
    std::set<std::string> declared;
    for (const auto& global : globals)
    {
        declared.insert(global.qualifiedName);
    }
    for (const auto& shadow : shadows)
    {
        declared.insert(shadow.second);
    }
    std::vector<CppGlobalDeclaration> alternates;
    for (const auto& global : globals)
    {
        if (!global.clangUsr || global.macro)
        {
            continue;
        }
        std::vector<std::string> names{global.qualifiedName};
        for (const auto& [usr, alternate] : shadows)
        {
            if (*global.clangUsr == usr)
            {
                names.push_back(alternate);
            }
        }
        // Each new name is expanded again, so aliases and directives compose; the bound keeps a cycle finite.
        for (std::size_t next = 0; next < names.size() && names.size() < 64; ++next)
        {
            const auto separator = names[next].rfind("::");
            if (separator == std::string::npos)
            {
                continue;
            }
            const auto path = names[next].substr(0, separator);
            std::vector<std::string> reached;
            for (const auto& [alias, target] : aliases)
            {
                if (path == target || path.starts_with(target + "::"))
                {
                    reached.push_back(alias + path.substr(target.size()) + "::" + global.name);
                }
            }
            for (const auto& [scope, target] : directives)
            {
                if (path == target || path.starts_with(target + "::"))
                {
                    auto alternate = scope + path.substr(target.size()) + "::" + global.name;
                    if (alternate.starts_with("::"))
                    {
                        alternate.erase(0, 2);
                    }
                    if (!declared.contains(alternate))
                    {
                        reached.push_back(std::move(alternate));
                    }
                }
            }
            for (auto& alternate : reached)
            {
                if (std::find(names.begin(), names.end(), alternate) == names.end())
                {
                    names.push_back(std::move(alternate));
                }
            }
        }
        for (std::size_t index = 1; index < names.size(); ++index)
        {
            auto copy = global;
            copy.qualifiedName = names[index];
            alternates.push_back(std::move(copy));
        }
    }
    globals.insert(globals.end(), std::make_move_iterator(alternates.begin()),
                   std::make_move_iterator(alternates.end()));
}

void collectGlobals(const clang::DeclContext& context, clang::ASTContext& astContext, clang::MangleContext& mangler,
                    std::set<const clang::VarDecl*>& seen, std::vector<CppGlobalDeclaration>& result)
{
    for (const clang::Decl* declaration : context.decls())
    {
        if (const auto* nested = llvm::dyn_cast<clang::NamespaceDecl>(declaration))
        {
            collectGlobals(*nested, astContext, mangler, seen, result);
            continue;
        }
        if (const auto* linkage = llvm::dyn_cast<clang::LinkageSpecDecl>(declaration))
        {
            collectGlobals(*linkage, astContext, mangler, seen, result);
            continue;
        }
        const auto* variable = llvm::dyn_cast<clang::VarDecl>(declaration);
        // EN: T15. A partial specialization of a variable template is a VarDecl of the namespace, but it is a
        //     template pattern: it has no symbol and no value (MSVC <type_traits>, `_Is_specialization_v`).
        // ES: T15. Una especializacion parcial de una plantilla de variable es un VarDecl del namespace, pero es un
        //     patron de plantilla: no tiene simbolo ni valor (<type_traits> de MSVC, `_Is_specialization_v`).
        if (!variable || !variable->isFileVarDecl() || variable->isImplicit() || variable->isTemplated() ||
            variable->getDeclName().isEmpty() || variable->getDeclContext()->isDependentContext() ||
            !seen.insert(variable->getCanonicalDecl()).second)
        {
            continue;
        }
        // EN: C5-03. The type is the composite of every redeclaration seen so far, which Clang gives the most recent
        //     one (C11 6.2.7): `extern int a[]; extern int a[4];` is `int[4]`, as is the reverse order. The first
        //     declaration alone kept `int[]` in the first order.
        // ES: C5-03. El tipo es el compuesto de todas las redeclaraciones, que Clang da a la mas reciente (C11 6.2.7):
        //     `extern int a[]; extern int a[4];` es `int[4]`, igual que el orden inverso. La primera declaracion sola
        //     conservaba `int[]` en el primer orden.
        variable = variable->getMostRecentDecl();
        CppGlobalDeclaration value;
        value.clangUsr = declarationUsr(variable);
        value.name = variable->getNameAsString();
        value.qualifiedName = variable->getQualifiedNameAsString();
        value.type = describeType(variable->getType(), astContext);
        if (!variable->getType()->isIncompleteType())
        {
            value.declarationAlignmentBits =
                astContext.getDeclAlign(variable).getQuantity() * astContext.getCharWidth();
        }
        // `extern T a[];` has no layout, but an explicit `_Alignas` is still part of its contract.
        // `extern T a[];` no tiene layout, pero un `_Alignas` explícito sigue siendo parte de su contrato.
        else if (variable->getType()->isIncompleteArrayType() && variable->getMaxAlignment() != 0)
        {
            value.declarationAlignmentBits = variable->getMaxAlignment();
        }
        value.externalLinkage = variable->isExternallyVisible();
        value.threadLocal = variable->getTLSKind() != clang::VarDecl::TLS_None;
        // EN: T10-004. Clang guards a C++ thread_local access with the CRT's on-demand TLS initialization unless
        //     a declaration is constinit or the visible definition is constant-initialized.
        // ES: T10-004. Clang protege el acceso a un thread_local C++ con la inicializacion TLS bajo demanda del
        //     CRT salvo que una declaracion sea constinit o la definicion visible tenga inicializacion constante.
        if (value.threadLocal && astContext.getLangOpts().CPlusPlus &&
            variable->getTLSKind() == clang::VarDecl::TLS_Dynamic)
        {
            bool constant = false;
            for (const auto* redeclaration : variable->redecls())
            {
                constant |= redeclaration->hasAttr<clang::ConstInitAttr>();
            }
            if (const auto* definition = variable->getDefinition())
            {
                constant |= definition->hasInit() && definition->hasConstantInitialization();
            }
            value.cppTlsOnDemand = !constant;
        }
        value.dllImport = variable->hasAttr<clang::DLLImportAttr>();
        // EN: T13-021, T13-022. A C++ variable with internal linkage (a namespace-scope constexpr or const one)
        //     has no symbol in any library. When it is const, not volatile, of scalar type and constant-
        //     initialized, it is exposed with the value that Clang's constant evaluator gives it.
        // ES: T13-021, T13-022. Una variable C++ con enlace interno (constexpr o const en un namespace) no tiene
        //     simbolo en ninguna biblioteca. Si es const, no volatile, escalar y de inicializacion constante, se
        //     expone con el valor que le da el evaluador de constantes de Clang.
        if (astContext.getLangOpts().CPlusPlus && !value.externalLinkage && !value.threadLocal)
        {
            value.constantValue = evaluateScalarConstant(*variable, astContext);
        }
        if (value.externalLinkage)
        {
            if (mangler.shouldMangleDeclName(variable))
            {
                llvm::SmallString<128> symbol;
                llvm::raw_svector_ostream stream(symbol);
                mangler.mangleName(clang::GlobalDecl(variable), stream);
                value.externalSymbol = std::string(symbol.str());
            }
            else
            {
                value.externalSymbol = value.name;
            }
        }
        const auto location = astContext.getSourceManager().getPresumedLoc(variable->getLocation());
        if (location.isValid())
        {
            value.location =
                CppSourcePoint{pathFromUtf8(location.getFilename()), location.getLine(), location.getColumn()};
        }
        result.push_back(std::move(value));
    }
}

CppAccess describeAccess(clang::AccessSpecifier access)
{
    switch (access)
    {
    case clang::AS_public:
        return CppAccess::Public;
    case clang::AS_protected:
        return CppAccess::Protected;
    case clang::AS_private:
        return CppAccess::Private;
    default:
        return CppAccess::None;
    }
}

// EN: T19-004. Whether every unnamed struct or union of a C++ record (an anonymous member, or the unnamed type of
//     a named member, also nested) is trivial: then it has the semantics of a C one and travels as a C carrier.
// ES: T19-004. Si todo struct o union sin nombre de un record C++ (un miembro anonimo, o el tipo sin nombre de un
//     miembro con nombre, tambien anidado) es trivial: entonces tiene la semantica de uno de C y viaja como un
//     portador C.
bool cppUnnamedRecordsAreTrivial(const clang::RecordDecl& owner, clang::ASTContext& context, unsigned depth = 0)
{
    if (depth > 32)
    {
        return false;
    }
    for (const auto* field : owner.fields())
    {
        clang::QualType element = field->getType();
        for (unsigned level = 0; level < 64; ++level)
        {
            if (const auto* array = context.getAsArrayType(element))
            {
                element = array->getElementType();
            }
            else if (element->isPointerType())
            {
                element = element->getPointeeType();
            }
            else
            {
                break;
            }
        }
        const auto* type = element->getAs<clang::RecordType>();
        const auto* definition = type ? type->getDecl()->getDefinition() : nullptr;
        if (!definition || !definition->getName().empty() || definition->getTypedefNameForAnonDecl())
        {
            continue;
        }
        const auto* cpp = llvm::dyn_cast<clang::CXXRecordDecl>(definition);
        if (!cpp || !cpp->isTriviallyCopyable() || !cpp->hasTrivialDefaultConstructor() ||
            !cpp->hasTrivialDestructor() || cpp->getNumBases() != 0 ||
            !cppUnnamedRecordsAreTrivial(*definition, context, depth + 1))
        {
            return false;
        }
    }
    return true;
}

// Capture nested C11 aggregates separately until their identities can be projected and persisted.
// EN: T08-D14: besides anonymous carriers, also the unnamed struct or union type of a named member, once per type.
// ES: T08-D14: ademas de los portadores anonimos, tambien el tipo struct o union sin nombre de un miembro con
//     nombre, una vez por tipo.
void collectAnonymousCRecords(const clang::RecordDecl& owner, clang::ASTContext& context,
                              std::vector<CppAnonymousCRecord>& output)
{
    struct Pending
    {
        const clang::RecordDecl* record;
        std::vector<std::size_t> path;
        std::string memberName;
        std::vector<std::size_t> siblings;
    };

    std::vector<Pending> pending;
    const auto enqueueFields =
        [&pending, &context](const clang::RecordDecl& parent, const std::vector<std::size_t>& base)
    {
        std::map<const clang::RecordDecl*, std::size_t> namedTypes;
        std::size_t index = 0;
        for (const auto* field : parent.fields())
        {
            auto path = base;
            path.push_back(index++);
            if (field->isAnonymousStructOrUnion())
            {
                const auto* type = field->getType()->getAs<clang::RecordType>();
                const auto* definition = type ? type->getDecl()->getDefinition() : nullptr;
                if (definition)
                {
                    pending.push_back({definition, std::move(path), {}, {}});
                }
                continue;
            }
            // EN: the unnamed record may be the member's type or the element of its arrays and pointers.
            // ES: el record sin nombre puede ser el tipo del miembro o el elemento de sus arreglos y punteros.
            clang::QualType element = field->getType();
            for (unsigned depth = 0; depth < 64; ++depth)
            {
                if (const auto* array = context.getAsArrayType(element))
                {
                    element = array->getElementType();
                }
                else if (element->isPointerType())
                {
                    element = element->getPointeeType();
                }
                else
                {
                    break;
                }
            }
            const auto* type = element->getAs<clang::RecordType>();
            const auto* definition = type ? type->getDecl()->getDefinition() : nullptr;
            if (!definition)
            {
                continue;
            }
            if (field->getName().empty() || !definition->getName().empty() || definition->getTypedefNameForAnonDecl())
            {
                continue;
            }
            const auto known = namedTypes.find(definition);
            if (known != namedTypes.end())
            {
                pending[known->second].siblings.push_back(path.back());
                continue;
            }
            namedTypes.emplace(definition, pending.size());
            pending.push_back({definition, std::move(path), field->getNameAsString(), {}});
        }
    };
    enqueueFields(owner, {});
    while (!pending.empty())
    {
        auto item = std::move(pending.back());
        pending.pop_back();
        const auto& layout = context.getASTRecordLayout(item.record);
        CppAnonymousCRecord result;
        result.carrierPath = item.path;
        result.memberName = item.memberName;
        result.siblingMemberIndices = item.siblings;
        result.kind = item.record->isUnion() ? CppRecordKind::Union : CppRecordKind::Struct;
        result.sizeBits = layout.getSize().getQuantity() * context.getCharWidth();
        result.alignmentBits = layout.getAlignment().getQuantity() * context.getCharWidth();
        unsigned index = 0;
        for (const auto* field : item.record->fields())
        {
            CppRecordField projected;
            projected.clangUsr = declarationUsr(field);
            projected.name = field->getNameAsString();
            projected.type = describeType(field->getType(), context);
            projected.access = CppAccess::Public;
            projected.offsetBits = layout.getFieldOffset(index);
            projected.isAnonymousCarrier = field->isAnonymousStructOrUnion();
            if (field->isBitField())
            {
                projected.bitWidth = field->getBitWidthValue();
            }
            ++index;
            result.fields.push_back(std::move(projected));
        }
        enqueueFields(*item.record, item.path);
        output.push_back(std::move(result));
    }
}

// EN: X2. A member function template whose template parameters all have defaults (MSVC's guards: a constructor's
//     `template <class _Alloc2 = _Alloc, enable_if_t<...> = 0>`, set's `template <bool _Multi2 = _Multi,
//     enable_if_t<!_Multi2, int> = 0> insert`) is instantiated with them as its record is imported and is then an
//     ordinary member; a substitution failure (the guard rejecting) leaves it out. Without Sema, the
//     specializations already instantiated.
// ES: X2. Una plantilla de funcion miembro cuyos parametros tienen todos valor por defecto se instancia con ellos
//     al importar su record y es un miembro normal; un fallo de sustitucion la deja fuera.
std::vector<const clang::CXXMethodDecl*> defaultedMemberSpecializations(const clang::CXXRecordDecl& record,
                                                                        clang::Sema* sema)
{
    std::vector<const clang::CXXMethodDecl*> result;
    if (record.isDependentContext())
    {
        return result;
    }
    for (const auto* member : record.decls())
    {
        auto* memberTemplate =
            const_cast<clang::FunctionTemplateDecl*>(llvm::dyn_cast<clang::FunctionTemplateDecl>(member));
        if (!memberTemplate || memberTemplate->getAccess() != clang::AS_public ||
            !llvm::isa<clang::CXXMethodDecl>(memberTemplate->getTemplatedDecl()) ||
            memberTemplate->getTemplatedDecl()->isConsteval() || memberTemplate->getTemplatedDecl()->isDeleted())
        {
            continue;
        }
        const auto* parameters = memberTemplate->getTemplateParameters();
        if (parameters->size() == 0 ||
            !std::all_of(parameters->begin(), parameters->end(),
                         [](const clang::NamedDecl* parameter)
                         {
                             if (const auto* type = llvm::dyn_cast<clang::TemplateTypeParmDecl>(parameter))
                             {
                                 return type->hasDefaultArgument() && !type->isParameterPack();
                             }
                             if (const auto* value = llvm::dyn_cast<clang::NonTypeTemplateParmDecl>(parameter))
                             {
                                 return value->hasDefaultArgument() && !value->isParameterPack();
                             }
                             return false;
                         }))
        {
            continue;
        }
        if (!sema)
        {
            for (const auto* specialization : memberTemplate->specializations())
            {
                if (const auto* method = llvm::dyn_cast<clang::CXXMethodDecl>(specialization);
                    method && !method->isInvalidDecl() && !method->isDeleted())
                {
                    result.push_back(method);
                }
            }
            continue;
        }
        clang::TemplateArgumentListInfo none;
        clang::sema::TemplateDeductionInfo info(memberTemplate->getLocation());
        clang::FunctionDecl* specialization = nullptr;
        clang::Sema::SFINAETrap trap(*sema);
        const auto outcome = sema->DeduceTemplateArguments(memberTemplate, &none, specialization, info);
        if (outcome == clang::TemplateDeductionResult::Success && specialization && !trap.hasErrorOccurred() &&
            !specialization->isInvalidDecl() && !specialization->isDeleted())
        {
            if (const auto* method = llvm::dyn_cast<clang::CXXMethodDecl>(specialization))
            {
                result.push_back(method);
            }
        }
    }
    return result;
}

// EN: X2. A record type a public method of an imported record takes or returns by value (set's
//     `pair<iterator, bool> insert(const int&)`) may be a class template specialization only declared, never
//     completed by the header; it is completed here (twice, for the types its own methods name), so it is imported
//     and the method maps. A specialization that fails to instantiate is left incomplete and its errors do not
//     stay in the session.
// ES: X2. Un tipo record que toma o devuelve por valor un metodo publico de un record importado puede ser una
//     especializacion solo declarada; se completa aqui para que se importe y el metodo se mapee.
bool completeMemberSignatureRecords(clang::ASTContext& astContext, clang::Sema& sema)
{
    auto& engine = sema.getDiagnostics();
    bool completedAny = false;
    for (int round = 0; round < 2; ++round)
    {
        std::vector<clang::QualType> pending;
        std::set<const clang::Type*> queued;
        const auto note = [&](clang::QualType type)
        {
            type = type.getNonReferenceType().getCanonicalType().getUnqualifiedType();
            const auto* specialization =
                llvm::dyn_cast_or_null<clang::ClassTemplateSpecializationDecl>(type->getAsCXXRecordDecl());
            if (specialization && !specialization->isCompleteDefinition() && !type->isDependentType() &&
                specialization->getSpecializationKind() == clang::TSK_Undeclared &&
                queued.insert(type.getTypePtr()).second)
            {
                pending.push_back(type);
            }
        };
        std::function<void(const clang::DeclContext&, unsigned)> walk =
            [&](const clang::DeclContext& scope, unsigned depth)
        {
            if (depth > 48)
            {
                return;
            }
            for (const auto* declaration : scope.decls())
            {
                if (llvm::isa<clang::NamespaceDecl>(declaration) || llvm::isa<clang::LinkageSpecDecl>(declaration) ||
                    llvm::isa<clang::ExportDecl>(declaration))
                {
                    walk(*llvm::cast<clang::DeclContext>(declaration), depth + 1);
                }
                std::vector<const clang::CXXRecordDecl*> records;
                if (const auto* record = llvm::dyn_cast<clang::CXXRecordDecl>(declaration))
                {
                    records.push_back(record);
                }
                if (const auto* classTemplate = llvm::dyn_cast<clang::ClassTemplateDecl>(declaration))
                {
                    for (const auto* specialization : classTemplate->specializations())
                    {
                        records.push_back(specialization);
                    }
                }
                for (const auto* record : records)
                {
                    if (!record->isCompleteDefinition() || record->isDependentContext())
                    {
                        continue;
                    }
                    for (const auto* method : record->methods())
                    {
                        if (method->getAccess() != clang::AS_public || method->isDeleted())
                        {
                            continue;
                        }
                        note(method->getReturnType());
                        for (const auto* parameter : method->parameters())
                        {
                            note(parameter->getType());
                        }
                    }
                    for (const auto* specialization : defaultedMemberSpecializations(*record, nullptr))
                    {
                        note(specialization->getReturnType());
                        for (const auto* parameter : specialization->parameters())
                        {
                            note(parameter->getType());
                        }
                    }
                    if (record->getDeclContext()->isNamespace() || record->getDeclContext()->isTranslationUnit())
                    {
                        walk(*record, depth + 1);
                    }
                }
            }
        };
        walk(*astContext.getTranslationUnitDecl(), 0);
        if (pending.empty())
        {
            return completedAny;
        }
        completedAny = true;
        for (const auto& type : pending)
        {
            const auto errorsBefore = engine.getNumErrors();
            (void)sema.isCompleteType(type->getAsCXXRecordDecl()->getLocation(), type);
            if (engine.getNumErrors() > errorsBefore && errorsBefore == 0)
            {
                engine.Reset(/*soft=*/true);
            }
        }
    }
    return completedAny;
}

void collectRecords(const clang::DeclContext& context, clang::ASTContext& astContext, clang::MangleContext& mangler,
                    std::set<const clang::TagDecl*>& seen, std::vector<CppRecordDeclaration>& result,
                    std::unordered_map<unsigned, std::string>& bufferHashes, clang::Sema* sema = nullptr,
                    std::vector<const clang::RecordDecl*>* observed = nullptr,
                    const std::set<std::string>* deducedConstructors = nullptr)
{
    for (const clang::Decl* declaration : context.decls())
    {
        if (const auto* nested = llvm::dyn_cast<clang::NamespaceDecl>(declaration))
        {
            // T13-007: the mirrors of NativeSharp structs are NativeSharp types. / Los espejos son tipos NativeSharp.
            if (nested->getParent()->isTranslationUnit() &&
                nested->getName() == llvm::StringRef(cppNativeStructNamespace.data(), cppNativeStructNamespace.size()))
            {
                continue;
            }
            collectRecords(*nested, astContext, mangler, seen, result, bufferHashes, sema, observed,
                           deducedConstructors);
            continue;
        }
        if (const auto* linkage = llvm::dyn_cast<clang::LinkageSpecDecl>(declaration))
        {
            collectRecords(*linkage, astContext, mangler, seen, result, bufferHashes, sema, observed,
                           deducedConstructors);
            continue;
        }
        // EN: T13-004. The specializations of a class template that Clang instantiated are records too.
        // ES: T13-004. Las especializaciones de una plantilla de clase que Clang instancio tambien son records.
        std::vector<const clang::RecordDecl*> candidates;
        if (const auto* classTemplate = llvm::dyn_cast<clang::ClassTemplateDecl>(declaration))
        {
            for (const auto* specialization : classTemplate->specializations())
            {
                if (specialization->isCompleteDefinition() && !specialization->isInvalidDecl() &&
                    cppSpecializationName(*specialization))
                {
                    candidates.push_back(specialization);
                }
            }
        }
        else if (const auto* plain = llvm::dyn_cast<clang::RecordDecl>(declaration))
        {
            candidates.push_back(plain);
        }
        for (const clang::RecordDecl* record : candidates)
        {
            if (record->isImplicit() || record->isDependentContext() || !seen.insert(record->getCanonicalDecl()).second)
            {
                continue;
            }
            if (const auto* definition = record->getDefinition())
            {
                record = definition;
            }
            const auto* specialization = llvm::dyn_cast<clang::ClassTemplateSpecializationDecl>(record);
            const auto specializationName = specialization ? cppSpecializationName(*specialization) : std::nullopt;
            if (specialization && !specializationName)
            {
                continue;
            }

            // EN: AT1. In C++ too, `typedef struct { ... } S;` names the anonymous record by its typedef name.
            // ES: AT1. Tambien en C++, `typedef struct { ... } S;` nombra el record anonimo por su typedef.
            const auto* anonymousAlias = record->getName().empty() ? record->getTypedefNameForAnonDecl() : nullptr;
            if (record->getName().empty() && !anonymousAlias)
            {
                continue;
            }

            CppRecordDeclaration value;
            value.clangUsr = declarationUsr(record);
            value.isCxx = astContext.getLangOpts().CPlusPlus;
            const bool cppUnnamedTrivial = value.isCxx && record->getDefinition() &&
                                           cppUnnamedRecordsAreTrivial(*record->getDefinition(), astContext);
            // L-051: the position in value.fields of each field the record declares, in Clang order, once base fields
            //     are promoted and sorted. / La posicion en value.fields de cada campo propio, en el orden de Clang.
            std::vector<std::size_t> ownFieldPosition;
            value.name = anonymousAlias ? anonymousAlias->getNameAsString() : record->getNameAsString();
            value.qualifiedName =
                anonymousAlias ? anonymousAlias->getQualifiedNameAsString() : record->getQualifiedNameAsString();
            if (specializationName)
            {
                value.name = *specializationName;
                value.qualifiedName = cppSpecializationQualifiedName(*specialization);
            }
            for (const clang::DeclContext* parent = record->getDeclContext(); parent != nullptr;
                 parent = parent->getParent())
            {
                if (const auto* ns = llvm::dyn_cast<clang::NamespaceDecl>(parent))
                {
                    if (ns->isAnonymousNamespace())
                    {
                        value.anonymousContext = true;
                    }
                    else
                    {
                        value.namespaceSegments.push_back(ns->getNameAsString());
                    }
                }
                else if (const auto* enclosing = llvm::dyn_cast<clang::RecordDecl>(parent))
                {
                    // T19-036: a specialization encloses with its NativeSharp name. / Con su nombre NativeSharp.
                    const auto name = cppEnclosingRecordName(*enclosing).value_or(enclosing->getNameAsString());
                    if (name.empty())
                    {
                        value.anonymousContext = true;
                    }
                    else
                    {
                        value.containingRecords.push_back(name);
                    }
                }
            }
            std::reverse(value.namespaceSegments.begin(), value.namespaceSegments.end());
            std::reverse(value.containingRecords.begin(), value.containingRecords.end());
            value.kind = record->isUnion()   ? CppRecordKind::Union
                         : record->isClass() ? CppRecordKind::Class
                                             : CppRecordKind::Struct;
            value.access = describeAccess(record->getAccess());
            value.complete = record->isCompleteDefinition();
            // EN: T19-036. A record nested in a named specialization has an exact identity; Clang's ODR hash is still
            //     left out inside any specialization, as before.
            // ES: T19-036. Un record anidado en una especializacion con nombre tiene identidad exacta; el hash ODR de
            // Clang
            //     se sigue omitiendo dentro de cualquier especializacion.
            bool insideSpecialization = false;
            for (const clang::DeclContext* current = record; current != nullptr; current = current->getParent())
            {
                const auto* enclosingSpecialization = llvm::dyn_cast<clang::ClassTemplateSpecializationDecl>(current);
                insideSpecialization |= enclosingSpecialization && !(current == record && specializationName);
                value.specializationContext |=
                    enclosingSpecialization &&
                    !(current == record ? specializationName.has_value()
                                        : cppSpecializationName(*enclosingSpecialization).has_value());
            }
            const auto location = astContext.getSourceManager().getPresumedLoc(record->getLocation());
            if (location.isValid())
            {
                value.location =
                    CppSourcePoint{pathFromUtf8(location.getFilename()), location.getLine(), location.getColumn()};
            }
            const auto physical = record->getLocation();
            if (physical.isFileID())
            {
                const auto& source = astContext.getSourceManager();
                const auto filename = source.getFilename(physical);
                const auto file = source.getFileID(physical);
                if (!filename.empty() && filename.front() != '<')
                {
                    if (auto hash = cachedFileBufferHash(source, file, bufferHashes))
                    {
                        value.sourceProvenance = CppRecordDeclaration::SourceProvenance{
                            pathFromUtf8(filename.str().c_str()), std::move(*hash), source.getFileOffset(physical)};
                    }
                }
            }
            if (value.complete)
            {
                if (!insideSpecialization)
                {
                    clang::ODRHash hash;
                    if (const auto* cppRecord = llvm::dyn_cast<clang::CXXRecordDecl>(record))
                    {
                        hash.AddCXXRecordDecl(cppRecord);
                    }
                    else
                    {
                        hash.AddRecordDecl(record);
                    }
                    value.odrHash = hash.CalculateHash();
                }
                const clang::ASTRecordLayout& layout = astContext.getASTRecordLayout(record);
                value.sizeBits = static_cast<std::uint64_t>(layout.getSize().getQuantity()) * astContext.getCharWidth();
                value.alignmentBits =
                    static_cast<std::uint64_t>(layout.getAlignment().getQuantity()) * astContext.getCharWidth();
                unsigned index = 0;
                for (const clang::FieldDecl* field : record->fields())
                {
                    CppRecordField projected;
                    projected.clangUsr = declarationUsr(field);
                    projected.name = field->getNameAsString();
                    projected.type = describeType(field->getType(), astContext);
                    projected.access = value.isCxx ? describeAccess(field->getAccess()) : CppAccess::Public;
                    // T19-004: also in a C++ record whose unnamed records are trivial. / Tambien en un record C++
                    //     cuyos records sin nombre son triviales.
                    projected.isAnonymousCarrier =
                        (!value.isCxx || cppUnnamedTrivial) && field->isAnonymousStructOrUnion();
                    projected.offsetBits = layout.getFieldOffset(index++);
                    if (field->isBitField())
                    {
                        projected.bitWidth = field->getBitWidthValue();
                    }
                    value.fields.push_back(std::move(projected));
                }
                if (const auto* cppRecord = llvm::dyn_cast<clang::CXXRecordDecl>(record))
                {
                    value.valueTraits = CppRecordValueTraits{cppRecord->isTriviallyCopyable(),
                                                             cppRecord->isStandardLayout(),
                                                             cppRecord->hasTrivialDefaultConstructor(),
                                                             cppRecord->hasTrivialDestructor(),
                                                             cppRecord->isPOD(),
                                                             cppRecord->hasNonLiteralTypeFieldsOrBases(),
                                                             cppRecordHasVolatileSubobject(*cppRecord)};
                    CppImplicitLifetimeMembers implicit;
                    implicit.defaultConstructor = cppRecord->needsImplicitDefaultConstructor();
                    implicit.copyConstructor = cppRecord->needsImplicitCopyConstructor();
                    implicit.moveConstructor = cppRecord->needsImplicitMoveConstructor();
                    implicit.destructor = cppRecord->needsImplicitDestructor();
                    for (const auto* method : cppRecord->methods())
                    {
                        if (!method->isImplicit())
                        {
                            continue;
                        }
                        if (const auto* ctor = llvm::dyn_cast<clang::CXXConstructorDecl>(method))
                        {
                            implicit.defaultConstructor |= ctor->isDefaultConstructor();
                            implicit.copyConstructor |= ctor->isCopyConstructor();
                            implicit.moveConstructor |= ctor->isMoveConstructor();
                        }
                        else if (llvm::isa<clang::CXXDestructorDecl>(method))
                        {
                            implicit.destructor = true;
                        }
                    }
                    value.implicitLifetimeMembers = implicit;
                    value.hasVirtualBases = cppRecord->getNumVBases() != 0; // X3-03
                    for (const clang::CXXBaseSpecifier& base : cppRecord->bases())
                    {
                        CppBaseDeclaration projected;
                        projected.type = describeType(base.getType(), astContext);
                        projected.access = describeAccess(base.getAccessSpecifier());
                        projected.isVirtual = base.isVirtual();
                        if (const auto* baseRecord = base.getType()->getAsCXXRecordDecl())
                        {
                            const clang::CharUnits offset = base.isVirtual() ? layout.getVBaseClassOffset(baseRecord)
                                                                             : layout.getBaseClassOffset(baseRecord);
                            projected.offsetBits =
                                static_cast<std::uint64_t>(offset.getQuantity()) * astContext.getCharWidth();
                        }
                        value.bases.push_back(std::move(projected));
                    }
                    // EN: Item 9.8. Static data members of public bases are members of the derived record too
                    //     (`Derived::value` from `std::true_type`-like traits), unless the record hides the name; they
                    //     keep the base's own storage symbol.
                    // ES: Item 9.8. Los miembros de datos static de las bases publicas tambien son del record derivado,
                    //     salvo que el record oculte el nombre; conservan el simbolo de almacenamiento de la base.
                    std::vector<const clang::VarDecl*> staticMembers;
                    std::set<std::string> staticNames;
                    std::set<std::string> ownHiddenNames;
                    for (const clang::Decl* member : cppRecord->decls())
                    {
                        if (const auto* named = llvm::dyn_cast<clang::NamedDecl>(member);
                            named && !named->isImplicit() && !llvm::isa<clang::VarDecl>(named) &&
                            !named->getName().empty())
                        {
                            ownHiddenNames.insert(named->getNameAsString());
                        }
                    }
                    std::set<const clang::CXXRecordDecl*> visitedStaticBases;
                    std::function<void(const clang::CXXRecordDecl&, unsigned)> gatherStatics =
                        [&](const clang::CXXRecordDecl& owner, unsigned depth)
                    {
                        for (const clang::Decl* member : owner.decls())
                        {
                            if (const auto* field = llvm::dyn_cast<clang::VarDecl>(member);
                                field && field->isStaticDataMember() && !field->isImplicit() &&
                                (depth == 0 || (field->getAccess() == clang::AS_public &&
                                                !ownHiddenNames.contains(field->getNameAsString()))) &&
                                staticNames.insert(field->getNameAsString()).second)
                            {
                                staticMembers.push_back(field);
                            }
                        }
                        if (depth >= 16 || !owner.hasDefinition())
                        {
                            return;
                        }
                        for (const auto& base : owner.bases())
                        {
                            if (base.getAccessSpecifier() == clang::AS_public)
                            {
                                if (const auto* baseRecord = base.getType()->getAsCXXRecordDecl();
                                    baseRecord && baseRecord->hasDefinition())
                                {
                                    if (visitedStaticBases.insert(baseRecord->getDefinition()).second)
                                    {
                                        gatherStatics(*baseRecord->getDefinition(), depth + 1);
                                    }
                                }
                            }
                        }
                    };
                    gatherStatics(*cppRecord, 0);
                    for (const clang::VarDecl* field : staticMembers)
                    {
                        CppStaticField projected;
                        projected.clangUsr = declarationUsr(field);
                        projected.name = field->getNameAsString();
                        projected.type = describeType(field->getType(), astContext);
                        projected.access = describeAccess(field->getAccess());
                        projected.threadLocal = field->getTLSKind() != clang::VarDecl::TLS_None;
                        // EN: T19-036. The same on-demand rule as a C++ global (T10-004).
                        // ES: T19-036. La misma regla bajo demanda que una global C++ (T10-004).
                        if (projected.threadLocal && field->getTLSKind() == clang::VarDecl::TLS_Dynamic)
                        {
                            bool constant = false;
                            for (const auto* redeclaration : field->redecls())
                            {
                                constant |= redeclaration->hasAttr<clang::ConstInitAttr>();
                            }
                            if (const auto* definition = field->getDefinition())
                            {
                                constant |= definition->hasInit() && definition->hasConstantInitialization();
                            }
                            projected.cppTlsOnDemand = !constant;
                        }
                        projected.dllImport = field->hasAttr<clang::DLLImportAttr>();
                        if (field->isExternallyVisible())
                        {
                            if (mangler.shouldMangleDeclName(field))
                            {
                                llvm::SmallString<128> symbol;
                                llvm::raw_svector_ostream stream(symbol);
                                mangler.mangleName(clang::GlobalDecl(field), stream);
                                projected.externalSymbol = std::string(symbol.str());
                            }
                            else
                            {
                                projected.externalSymbol = projected.name;
                            }
                        }
                        if (!projected.threadLocal && !projected.dllImport && field->getType().isConstQualified() &&
                            !field->getType()->isReferenceType())
                        {
                            projected.constantValue = evaluateScalarConstant(*field, astContext);
                        }
                        value.staticFields.push_back(std::move(projected));
                    }
                    const auto captureMethod = [&](const clang::CXXMethodDecl* method)
                    {
                        CppMethodDeclaration projected;
                        projected.clangUsr = declarationUsr(method);
                        // X2: the siblings for whose argument types C++ could select this overload (Item 9.1). / Las
                        //     hermanas para cuyos tipos de argumento C++ podria elegir esta sobrecarga.
                        // X2: constructors too (looked up by the constructor name). / Tambien los constructores.
                        if (sema && !llvm::isa<clang::CXXDestructorDecl>(method) &&
                            (method->getDeclName().isIdentifier() || llvm::isa<clang::CXXConstructorDecl>(method)))
                        {
                            std::vector<std::string> viable;
                            const auto location = method->getLocation();
                            for (auto* found : cppRecord->lookup(method->getDeclName()))
                            {
                                const clang::NamedDecl* target = found;
                                if (const auto* shadow = llvm::dyn_cast<clang::UsingShadowDecl>(target))
                                {
                                    target = shadow->getTargetDecl();
                                }
                                std::vector<const clang::CXXMethodDecl*> siblings;
                                if (const auto* sibling = llvm::dyn_cast<clang::CXXMethodDecl>(target))
                                {
                                    siblings.push_back(sibling);
                                }
                                else if (const auto* siblingTemplate =
                                             llvm::dyn_cast<clang::FunctionTemplateDecl>(target))
                                {
                                    for (const auto* specialization : siblingTemplate->specializations())
                                    {
                                        if (const auto* sibling = llvm::dyn_cast<clang::CXXMethodDecl>(specialization))
                                        {
                                            siblings.push_back(sibling);
                                        }
                                    }
                                }
                                for (const auto* sibling : siblings)
                                {
                                    if (sibling == method || sibling->getNumParams() != method->getNumParams())
                                    {
                                        continue;
                                    }
                                    // The receiver a call selecting the sibling has: rvalue for `&&`, const for a const
                                    //     sibling. / El receptor de una llamada que elige la hermana.
                                    const bool rvalueReceiver = sibling->getRefQualifier() == clang::RQ_RValue;
                                    if ((method->getRefQualifier() == clang::RQ_RValue && !rvalueReceiver) ||
                                        (method->getRefQualifier() == clang::RQ_LValue && rvalueReceiver &&
                                         !method->isConst()) ||
                                        (!method->isConst() && sibling->isConst()))
                                    {
                                        continue;
                                    }
                                    bool accepts = true;
                                    for (unsigned index = 0; accepts && index < method->getNumParams(); ++index)
                                    {
                                        const auto argumentType = sibling->getParamDecl(index)->getType();
                                        const auto valueType = argumentType.getNonReferenceType();
                                        const auto kind =
                                            argumentType->isRValueReferenceType() ? clang::VK_XValue
                                            : argumentType->isLValueReferenceType() || valueType->isRecordType()
                                                ? clang::VK_LValue
                                                : clang::VK_PRValue;
                                        clang::OpaqueValueExpr argument(location, valueType, kind);
                                        clang::Sema::SFINAETrap trap(*sema);
                                        const auto entity = clang::InitializedEntity::InitializeParameter(
                                            astContext, method->getParamDecl(index)->getType(), false);
                                        accepts = sema->CanPerformCopyInitialization(entity, &argument) &&
                                                  !trap.hasErrorOccurred();
                                    }
                                    if (accepts)
                                    {
                                        if (const auto usr = declarationUsr(sibling))
                                        {
                                            viable.push_back(*usr);
                                        }
                                    }
                                }
                            }
                            projected.viableForSiblings = std::move(viable);
                        }
                        const auto* ctor = llvm::dyn_cast<clang::CXXConstructorDecl>(method);
                        const auto* dtor = llvm::dyn_cast<clang::CXXDestructorDecl>(method);
                        projected.kind = ctor   ? CppMethodKind::Constructor
                                         : dtor ? CppMethodKind::Destructor
                                                : CppMethodKind::Method;
                        projected.name = method->getNameAsString();
                        projected.qualifiedName = method->getQualifiedNameAsString();
                        clang::QualType resolvedMethodType = method->getType();
                        // EN: T11-007. A destructor or a defaulted special member declared without an exception
                        //     specification is implicitly noexcept or not; Sema evaluates that specification.
                        //     Resolve before formatting canonicalFunctionType so sessions that evaluated the
                        //     exception spec earlier agree with sessions that resolve it here.
                        // ES: T11-007. Un destructor o un miembro especial por defecto declarado sin especificacion
                        //     de excepciones es noexcept o no de forma implicita; Sema evalua esa especificacion.
                        if (const auto* prototype = resolvedMethodType->getAs<clang::FunctionProtoType>())
                        {
                            if (sema && !method->isDeleted() &&
                                prototype->getExceptionSpecType() == clang::EST_Unevaluated)
                            {
                                if (const auto* resolved = sema->ResolveExceptionSpec(method->getLocation(), prototype))
                                {
                                    prototype = resolved;
                                    resolvedMethodType = clang::QualType(prototype, 0);
                                }
                            }
                            if (prototype && !clang::isUnresolvedExceptionSpec(prototype->getExceptionSpecType()))
                            {
                                projected.isNonThrowing = prototype->isNothrow();
                            }
                        }
                        projected.canonicalFunctionType = resolvedMethodType.getCanonicalType().getAsString();
                        if (const auto* type = method->getType()->getAs<clang::FunctionType>())
                        {
                            projected.callingConvention =
                                clang::FunctionType::getNameForCallConv(type->getCallConv()).str();
                        }
                        switch (method->getRefQualifier())
                        {
                        case clang::RQ_LValue:
                            projected.refQualifier = CppMethodRefQualifier::LValue;
                            break;
                        case clang::RQ_RValue:
                            projected.refQualifier = CppMethodRefQualifier::RValue;
                            break;
                        case clang::RQ_None:
                            break;
                        }
                        projected.returnType = describeType(method->getReturnType(), astContext);
                        projected.access = describeAccess(method->getAccess());
                        projected.isStatic = method->isStatic();
                        projected.isConst = method->isConst();
                        projected.isVolatile = method->isVolatile();
                        projected.dllImport = method->hasAttr<clang::DLLImportAttr>();
                        projected.isVirtual = method->isVirtual();
                        projected.isPureVirtual = method->isPureVirtual();
                        projected.isDeleted = method->isDeleted();
                        projected.isTrivial = method->isTrivial();
                        projected.isExplicit = ctor != nullptr && ctor->isExplicit();
                        projected.variadic = method->isVariadic();
                        for (const clang::ParmVarDecl* parameter : method->parameters())
                        {
                            CppFunctionParameter captured{
                                parameter->getNameAsString(), parameter->getType().getAsString(),
                                parameter->getType().getCanonicalType().getAsString(),
                                describeType(parameter->getType(), astContext), parameter->hasDefaultArg()};
                            captureDefaultArgument(*parameter, astContext, captured);
                            if (const auto* size = parameter->getAttr<clang::PassObjectSizeAttr>())
                            {
                                captured.objectSizeMode = static_cast<std::uint8_t>(size->getType());
                                captured.objectSizeDynamic = size->isDynamic();
                            }
                            projected.parameters.push_back(std::move(captured));
                        }
                        // X1-03: a deleted ordinary method keeps its name for selection; a call to it is rejected, so
                        //     the symbol is never referenced. / Un metodo ordinario eliminado conserva su nombre para
                        //     la seleccion; una llamada a el se rechaza, asi el simbolo nunca se referencia.
                        if (method->isExternallyVisible() && (!method->isDeleted() || (!ctor && !dtor)))
                        {
                            llvm::SmallString<128> symbol;
                            llvm::raw_svector_ostream stream(symbol);
                            if (ctor)
                            {
                                mangler.mangleName(clang::GlobalDecl(ctor, clang::Ctor_Complete), stream);
                            }
                            else if (dtor)
                            {
                                // Clang's MS ABI uses the base destructor for a complete object
                                // when no virtual bases exist (MicrosoftCXXABI.cpp:1703).
                                const auto variant = astContext.getTargetInfo().getCXXABI().isMicrosoft() &&
                                                             dtor->getParent()->getNumVBases() == 0
                                                         ? clang::Dtor_Base
                                                         : clang::Dtor_Complete;
                                mangler.mangleName(clang::GlobalDecl(dtor, variant), stream);
                            }
                            else
                            {
                                mangler.mangleName(clang::GlobalDecl(method), stream);
                            }
                            projected.externalSymbol = std::string(symbol.str());
                        }
                        return projected;
                    };
                    const auto ownerUsr = declarationUsr(cppRecord);
                    // EN: X2. A constructor template whose template parameters all have defaults (MSVC's guards,
                    //     `template <class _Alloc2 = _Alloc, enable_if_t<...> = 0> basic_string(const _Elem*)`) is
                    //     instantiated with them as the record is imported, and is then an ordinary constructor; a
                    //     substitution failure (the guard rejecting) leaves it out.
                    // ES: X2. Un constructor plantilla cuyos parametros de plantilla tienen todos valor por defecto se
                    //     instancia con ellos al importar el record y es un constructor normal; un fallo de sustitucion
                    //     lo deja fuera.
                    std::vector<const clang::CXXMethodDecl*> recordMethods(cppRecord->method_begin(),
                                                                           cppRecord->method_end());
                    for (const auto* specialization : defaultedMemberSpecializations(*cppRecord, sema))
                    {
                        recordMethods.push_back(specialization);
                    }
                    // EN: T6. A constructor template makes a construction ask Clang to deduce one; the specializations
                    //     deduced in this session are captured, with their access (T7 checks it on the selected one),
                    //     as constructors of their own list.
                    for (const auto* member : cppRecord->decls())
                    {
                        const auto* constructorTemplate = llvm::dyn_cast<clang::FunctionTemplateDecl>(member);
                        if (!constructorTemplate ||
                            !llvm::isa<clang::CXXConstructorDecl>(constructorTemplate->getTemplatedDecl()))
                        {
                            continue;
                        }
                        value.hasConstructorTemplates = true;
                        if (!deducedConstructors)
                        {
                            continue;
                        }
                        for (const auto* specialization : constructorTemplate->specializations())
                        {
                            const auto* constructor = llvm::dyn_cast<clang::CXXConstructorDecl>(specialization);
                            const auto usr = constructor ? declarationUsr(constructor) : std::nullopt;
                            if (!usr || !deducedConstructors->contains(*usr) || constructor->isInvalidDecl() ||
                                constructor->isDeleted() || !constructor->isDefined())
                            {
                                continue;
                            }
                            value.deducedConstructors.push_back(captureMethod(constructor));
                        }
                    }
                    for (const clang::CXXMethodDecl* method : recordMethods)
                    {
                        if (method->isImplicit() || method->isDependentContext() ||
                            method->getDescribedFunctionTemplate())
                        {
                            continue;
                        }
                        CppMethodDeclaration projected = captureMethod(method);
                        // EN: T19-006. A public method with default arguments (a method carries none to NativeSharp) is
                        //     called with fewer arguments through one Clang adapter per number of written arguments: a
                        //     free adapter for a static method, a member adapter (self first) for an instance method.
                        // ES: T19-006. Un metodo publico con argumentos predeterminados (un metodo no lleva ninguno a
                        //     NativeSharp) se llama con menos argumentos por un adaptador de Clang por cada numero de
                        //     argumentos escritos: uno libre para un metodo estatico, uno de miembro para uno de
                        //     instancia.
                        // EN: T19-006. A public constructor with default arguments too, by a free adapter that
                        // constructs
                        //     the object in place; a copy or move constructor (a reference to the record first) stays
                        //     as it is.
                        // ES: T19-006. Tambien un constructor publico con argumentos predeterminados, por un adaptador
                        //     libre que construye el objeto en su lugar; un constructor de copia o de movimiento (una
                        //     referencia al record primero) queda como esta.
                        const auto* ctor = llvm::dyn_cast<clang::CXXConstructorDecl>(method);
                        const bool adaptable =
                            projected.kind == CppMethodKind::Method ||
                            (projected.kind == CppMethodKind::Constructor && ctor && !ctor->isCopyOrMoveConstructor());
                        const bool hasNonTrivialByValueParam =
                            adaptable && !projected.variadic && !projected.isDeleted &&
                            projected.access == CppAccess::Public && projected.externalSymbol && projected.clangUsr &&
                            ownerUsr && projected.refQualifier == CppMethodRefQualifier::None &&
                            std::any_of(method->param_begin(), method->param_end(),
                                        [](const clang::ParmVarDecl* p)
                                        {
                                            return cppNonTrivialRecordValue(p->getType());
                                        });
                        const auto thunkStart = adaptable && !projected.variadic && !projected.isDeleted &&
                                                        projected.access == CppAccess::Public &&
                                                        projected.externalSymbol && projected.clangUsr && ownerUsr &&
                                                        projected.refQualifier == CppMethodRefQualifier::None
                                                    ? defaultArgumentThunkStart(projected.parameters, true)
                                                    : std::nullopt;
                        // L01: non-trivial C++ record parameters passed by value travel through the member/ctor adapter
                        // as `const T&` (or `T&&` for move-only), matching X2-05 free-function by-value adapters.
                        const auto adaptByValueParameters = [&](CppMethodDeclaration& target, std::size_t arity)
                        {
                            std::vector<clang::QualType> paramTypes;
                            paramTypes.reserve(arity);
                            for (std::size_t idx = 0; idx < arity && idx < method->getNumParams(); ++idx)
                            {
                                auto type = method->getParamDecl(static_cast<unsigned>(idx))->getType();
                                if (cppNonTrivialRecordValue(type))
                                {
                                    type = cppByValueAdapterType(astContext, type);
                                    auto& param = target.parameters[idx];
                                    param.typeSpelling = type.getAsString();
                                    param.canonicalTypeSpelling = type.getCanonicalType().getAsString();
                                    param.type = describeType(type, astContext);
                                }
                                paramTypes.push_back(type);
                            }
                            clang::FunctionProtoType::ExtProtoInfo info;
                            if (const auto* proto = method->getType()->getAs<clang::FunctionProtoType>())
                            {
                                info.ExceptionSpec = proto->getExtProtoInfo().ExceptionSpec;
                            }
                            target.canonicalFunctionType =
                                astContext.getFunctionType(method->getReturnType(), paramTypes, info)
                                    .getCanonicalType()
                                    .getAsString();
                        };
                        if (thunkStart)
                        {
                            for (std::size_t arity = *thunkStart; arity < projected.parameters.size(); ++arity)
                            {
                                CppMethodDeclaration thunk = projected;
                                thunk.parameters.resize(arity);
                                const auto symbol =
                                    cppDefaultArgumentThunkSymbol(*ownerUsr, *projected.clangUsr, arity);
                                if (projected.isStatic || projected.kind == CppMethodKind::Constructor)
                                {
                                    thunk.externalSymbol = symbol;
                                }
                                else
                                {
                                    thunk.dispatchSymbol = symbol;
                                }
                                thunk.isTrivial = false;
                                thunk.clangUsr = cppDefaultArgumentThunkUsr(*projected.clangUsr, arity);
                                if (hasNonTrivialByValueParam)
                                {
                                    adaptByValueParameters(thunk, arity);
                                }
                                else
                                {
                                    thunk.canonicalFunctionType =
                                        truncatedCanonicalFunctionType(*method, arity, astContext);
                                }
                                thunk.isVirtual = false;
                                thunk.isPureVirtual = false;
                                thunk.dllImport = false;
                                value.methods.push_back(std::move(thunk));
                            }
                            for (auto& parameter : projected.parameters)
                            {
                                clearDefaultArgument(parameter);
                            }
                        }
                        if (hasNonTrivialByValueParam)
                        {
                            const std::size_t fullArity = projected.parameters.size();
                            const auto symbol =
                                cppDefaultArgumentThunkSymbol(*ownerUsr, *projected.clangUsr, fullArity);
                            if (projected.isStatic || projected.kind == CppMethodKind::Constructor)
                            {
                                projected.externalSymbol = symbol;
                            }
                            else
                            {
                                projected.dispatchSymbol = symbol;
                            }
                            projected.isTrivial = false;
                            projected.clangUsr = cppDefaultArgumentThunkUsr(*projected.clangUsr, fullArity);
                            adaptByValueParameters(projected, fullArity);
                            projected.isVirtual = false;
                            projected.isPureVirtual = false;
                            projected.dllImport = false;
                        }
                        value.methods.push_back(std::move(projected));
                    }
                    // EN: CS1. A record without `operator[]` whose only public, non-explicit, non-const conversion to a
                    //     pointer to a non-const arithmetic type (`btVector3::operator btScalar*()`) is subscripted in
                    //     C++ through that conversion (`v[i]`). It gets an `operator[](int)` returning the element by
                    //     reference, called through an adapter that subscripts the converted pointer, so `v[i]` reads
                    //     and writes the element as in C++.
                    // ES: CS1. Un record sin `operator[]` con una sola conversion publica no explicita y no const a
                    // puntero
                    //     a un tipo aritmetico no const se indexa en C++ a traves de esa conversion (`v[i]`). Recibe un
                    //     `operator[](int)` que devuelve el elemento por referencia, llamado mediante un adaptador que
                    //     indexa el puntero convertido, asi `v[i]` lee y escribe el elemento como en C++.
                    if (ownerUsr && !cppRecord->isDependentContext())
                    {
                        bool subscript = false;
                        std::vector<const clang::CXXRecordDecl*> subscriptScopes{cppRecord};
                        while (!subscriptScopes.empty() && !subscript)
                        {
                            const auto* scope = subscriptScopes.back();
                            subscriptScopes.pop_back();
                            for (const auto* method : scope->methods())
                            {
                                if (method->getOverloadedOperator() == clang::OO_Subscript)
                                {
                                    subscript = true;
                                }
                            }
                            for (const auto& base : scope->bases())
                            {
                                if (const auto* baseRecord = base.getType()->getAsCXXRecordDecl();
                                    baseRecord && baseRecord->isCompleteDefinition())
                                {
                                    subscriptScopes.push_back(baseRecord);
                                }
                            }
                        }
                        // CS1: one subscript for the non-const conversion and, beside it, one for a const conversion to
                        //     the const element (`operator const btScalar*() const`), which a readonly receiver
                        //     selects. / Uno para la conversion no const y otro para una conversion const al elemento
                        //     const, que elige un receptor de solo lectura.
                        for (const bool constReceiver : {false, true})
                        {
                            const clang::CXXConversionDecl* conversion = nullptr;
                            std::size_t candidates = 0;
                            for (const auto* found : cppRecord->getVisibleConversionFunctions())
                            {
                                const auto* candidate =
                                    llvm::dyn_cast<clang::CXXConversionDecl>(found->getUnderlyingDecl());
                                if (!candidate || candidate->getAccess() != clang::AS_public ||
                                    candidate->isExplicit() || candidate->isConst() != constReceiver)
                                {
                                    continue;
                                }
                                const auto target = candidate->getConversionType();
                                if (!target->isPointerType())
                                {
                                    continue;
                                }
                                const auto pointee = target->getPointeeType();
                                if (pointee.isConstQualified() != constReceiver || !pointee->isArithmeticType())
                                {
                                    continue;
                                }
                                conversion = candidate;
                                ++candidates;
                            }
                            const auto conversionUsr = conversion ? declarationUsr(conversion) : std::nullopt;
                            if (subscript || candidates != 1 || !conversionUsr)
                            {
                                continue;
                            }
                            const auto element = conversion->getConversionType()->getPointeeType();
                            const auto reference = astContext.getLValueReferenceType(element);
                            CppMethodDeclaration subscriptMethod;
                            subscriptMethod.clangUsr = *conversionUsr + "#conv-subscript";
                            subscriptMethod.kind = CppMethodKind::Method;
                            subscriptMethod.name = "operator[]";
                            subscriptMethod.qualifiedName = cppRecord->getQualifiedNameAsString() + "::operator[]";
                            clang::FunctionProtoType::ExtProtoInfo prototype;
                            if (constReceiver)
                            {
                                prototype.TypeQuals.addConst();
                            }
                            subscriptMethod.canonicalFunctionType =
                                astContext.getFunctionType(reference, {astContext.IntTy}, prototype)
                                    .getCanonicalType()
                                    .getAsString();
                            subscriptMethod.callingConvention = "cdecl";
                            subscriptMethod.returnType = describeType(reference, astContext);
                            subscriptMethod.access = CppAccess::Public;
                            subscriptMethod.isConst = constReceiver;
                            subscriptMethod.parameters.push_back(CppFunctionParameter{
                                "i", "int", "int", describeType(astContext.IntTy, astContext), false});
                            const auto symbol = cppMemberOperatorSymbol(*ownerUsr, *conversionUsr + "#conv-subscript");
                            subscriptMethod.externalSymbol = symbol;
                            subscriptMethod.dispatchSymbol = symbol;
                            value.methods.push_back(std::move(subscriptMethod));
                        }
                    }
                    std::set<std::string> ownNames;
                    for (const auto& field : value.fields)
                    {
                        ownNames.insert(field.name);
                    }
                    for (const auto& method : value.methods)
                    {
                        ownNames.insert(method.name);
                    }
                    const auto recordUsr = declarationUsr(cppRecord);
                    // EN: T12-005. A virtual method is called through the Clang adapter, so the call dispatches
                    //     through the vtable of the object as C++ does.
                    // ES: T12-005. Un metodo virtual se llama mediante el adaptador de Clang, asi que la llamada
                    //     despacha por la vtable del objeto como en C++.
                    for (auto& method : value.methods)
                    {
                        if (method.isVirtual && method.kind == CppMethodKind::Method && !method.isStatic && recordUsr &&
                            method.clangUsr)
                        {
                            method.dispatchSymbol = cppMemberThunkSymbol(*recordUsr, *method.clangUsr);
                        }
                    }
                    // EN: T12-001. The fields of public non-virtual bases are fields of the derived object at
                    //     Clang's offset. A name the derived record or a nearer base declares hides the base
                    //     field, and a name two bases reach at the same depth is ambiguous, as in C++, so neither
                    //     is promoted. A virtual base has no fixed offset and stays out.
                    // ES: T12-001. Los campos de las bases publicas no virtuales son campos del objeto derivado en
                    //     el offset de Clang. Un nombre que declara el derivado o una base mas cercana oculta el
                    //     campo de la base, y un nombre que dos bases alcanzan a la misma profundidad es ambiguo,
                    //     como en C++, asi que no se promueve ninguno. Una base virtual no tiene offset fijo.
                    std::set<std::string> declared;
                    // L-051: the declared fields come first, before the promoted ones. / Los campos propios van
                    // primero.
                    const std::size_t ownFieldCount = value.fields.size();
                    for (const auto& field : value.fields)
                    {
                        declared.insert(field.name);
                    }
                    for (const auto& method : value.methods)
                    {
                        declared.insert(method.name);
                    }
                    std::vector<std::pair<const clang::CXXRecordDecl*, std::uint64_t>> level{{cppRecord, 0}};
                    for (std::size_t depth = 0; depth < 32 && !level.empty(); ++depth)
                    {
                        std::vector<std::pair<const clang::CXXRecordDecl*, std::uint64_t>> next;
                        std::map<std::string, std::vector<CppRecordField>> reached;
                        std::set<std::string> methodNames;
                        for (const auto& [derived, derivedOffset] : level)
                        {
                            const auto& derivedLayout = astContext.getASTRecordLayout(derived);
                            for (const clang::CXXBaseSpecifier& base : derived->bases())
                            {
                                const auto* baseRecord = base.getType()->getAsCXXRecordDecl();
                                if (base.isVirtual() || base.getAccessSpecifier() != clang::AS_public || !baseRecord ||
                                    !baseRecord->isCompleteDefinition() || baseRecord->isDependentContext())
                                {
                                    continue;
                                }
                                const auto baseOffset =
                                    derivedOffset + static_cast<std::uint64_t>(
                                                        derivedLayout.getBaseClassOffset(baseRecord).getQuantity()) *
                                                        astContext.getCharWidth();
                                const auto& baseLayout = astContext.getASTRecordLayout(baseRecord);
                                unsigned fieldIndex = 0;
                                for (const clang::FieldDecl* field : baseRecord->fields())
                                {
                                    const auto offset = baseLayout.getFieldOffset(fieldIndex++);
                                    if ((field->getAccess() != clang::AS_public &&
                                         field->getAccess() != clang::AS_protected) ||
                                        field->isAnonymousStructOrUnion() || field->getName().empty())
                                    {
                                        continue;
                                    }
                                    CppRecordField promoted;
                                    promoted.clangUsr = declarationUsr(field);
                                    promoted.name = field->getNameAsString();
                                    promoted.type = describeType(field->getType(), astContext);
                                    promoted.access = field->getAccess() == clang::AS_protected ? CppAccess::Protected
                                                                                                : CppAccess::Public;
                                    promoted.offsetBits = baseOffset + offset;
                                    if (field->isBitField())
                                    {
                                        promoted.bitWidth = field->getBitWidthValue();
                                    }
                                    reached[promoted.name].push_back(std::move(promoted));
                                }
                                for (const auto* method : baseRecord->methods())
                                {
                                    if (!method->isImplicit())
                                    {
                                        methodNames.insert(method->getNameAsString());
                                    }
                                }
                                next.emplace_back(baseRecord, baseOffset);
                            }
                        }
                        for (auto& [name, fields] : reached)
                        {
                            if (declared.contains(name))
                            {
                                continue;
                            }
                            if (fields.size() == 1 && !methodNames.contains(name))
                            {
                                value.fields.push_back(std::move(fields.front()));
                            }
                        }
                        for (const auto& [name, fields] : reached)
                        {
                            declared.insert(name);
                        }
                        declared.insert(methodNames.begin(), methodNames.end());
                        level = std::move(next);
                    }
                    // EN: T12-003. Every base reached only through public non-virtual derivation, by one path, is a
                    //     pointer conversion target at the sum of Clang's base offsets along that path.
                    // ES: T12-003. Toda base alcanzada solo por derivacion publica no virtual, por un camino, es
                    //     destino de conversion de puntero, en la suma de los offsets de base de Clang del camino.
                    {
                        std::vector<const clang::CXXRecordDecl*> pendingBases{cppRecord};
                        std::set<const clang::CXXRecordDecl*> reachedBases;
                        while (!pendingBases.empty())
                        {
                            const auto* current = pendingBases.back();
                            pendingBases.pop_back();
                            for (const clang::CXXBaseSpecifier& base : current->bases())
                            {
                                if (const auto* baseRecord = base.getType()->getAsCXXRecordDecl();
                                    baseRecord && baseRecord->isCompleteDefinition() &&
                                    !baseRecord->isDependentContext() &&
                                    reachedBases.insert(baseRecord->getCanonicalDecl()).second)
                                {
                                    pendingBases.push_back(baseRecord);
                                }
                            }
                        }
                        for (const auto* baseRecord : reachedBases)
                        {
                            const auto baseUsr = declarationUsr(baseRecord);
                            clang::CXXBasePaths paths(true, true, true);
                            if (!baseUsr || !cppRecord->isDerivedFrom(baseRecord, paths) ||
                                paths.isAmbiguous(
                                    astContext.getCanonicalType(astContext.getCanonicalTagType(baseRecord))))
                            {
                                continue;
                            }
                            const auto& path = paths.front();
                            std::uint64_t offset = 0;
                            bool direct = path.Access == clang::AS_public;
                            for (const auto& element : path)
                            {
                                const auto* step = element.Base->getType()->getAsCXXRecordDecl();
                                if (element.Base->isVirtual() ||
                                    element.Base->getAccessSpecifier() != clang::AS_public || !step)
                                {
                                    direct = false;
                                    break;
                                }
                                offset += static_cast<std::uint64_t>(astContext.getASTRecordLayout(element.Class)
                                                                         .getBaseClassOffset(step)
                                                                         .getQuantity());
                            }
                            if (direct)
                            {
                                value.upcasts.push_back({*baseUsr, offset});
                            }
                        }
                        std::sort(value.upcasts.begin(), value.upcasts.end(),
                                  [](const auto& a, const auto& b)
                                  {
                                      return a.baseClangUsr < b.baseClangUsr;
                                  });
                    }
                    // The object layout reads fields in address order; base subobjects precede the derived fields.
                    // EN: L-051. The sort is done over positions, so each declared field's new position is known: the
                    //     carrier paths of anonymous records (collectAnonymousCRecords) count only declared fields.
                    // ES: L-051. El orden se hace sobre posiciones, asi se conoce la nueva posicion de cada campo
                    // propio:
                    //     las rutas de los portadores de records anonimos cuentan solo los campos propios.
                    {
                        std::vector<std::size_t> order(value.fields.size());
                        for (std::size_t index = 0; index < order.size(); ++index)
                        {
                            order[index] = index;
                        }
                        std::stable_sort(order.begin(), order.end(),
                                         [&](std::size_t a, std::size_t b)
                                         {
                                             return value.fields[a].offsetBits.value_or(0) <
                                                    value.fields[b].offsetBits.value_or(0);
                                         });
                        std::vector<CppRecordField> sorted;
                        sorted.reserve(order.size());
                        std::vector<std::size_t> position(order.size());
                        for (std::size_t index = 0; index < order.size(); ++index)
                        {
                            position[order[index]] = index;
                            sorted.push_back(std::move(value.fields[order[index]]));
                        }
                        value.fields = std::move(sorted);
                        ownFieldPosition.assign(
                            position.begin(),
                            position.begin() + static_cast<std::ptrdiff_t>(std::min(ownFieldCount, position.size())));
                    }
                    // Public inherited methods participate in derived lookup. Instance calls use an adapter to
                    // adjust the receiver; static calls retain the original symbol or a default-argument adapter.
                    if (recordUsr)
                    {
                        std::set<std::string> hidden = ownNames;
                        // X2: `using Base::name;` brings the base's members of that name back next to the record's own
                        //     (std::set's `using _Mybase::insert;`). / `using Base::name;` vuelve a traer los miembros
                        //     de la base con ese nombre junto a los propios.
                        for (const auto* member : cppRecord->decls())
                        {
                            if (const auto* usingDeclaration = llvm::dyn_cast<clang::UsingDecl>(member);
                                usingDeclaration && usingDeclaration->getAccess() == clang::AS_public)
                            {
                                hidden.erase(usingDeclaration->getNameAsString());
                            }
                        }
                        std::vector<const clang::CXXRecordDecl*> bases{cppRecord};
                        for (std::size_t depth = 0; depth < 32 && !bases.empty(); ++depth)
                        {
                            std::vector<const clang::CXXRecordDecl*> next;
                            std::map<std::string, std::set<const clang::CXXRecordDecl*>> owners;
                            std::map<std::string, std::vector<const clang::CXXMethodDecl*>> overloads;
                            // UD1: protected base members a public `using Base::name;` makes public in the record
                            //     that declares it (std::shared_ptr's `using _Mybase::get;`).
                            std::set<const clang::CXXMethodDecl*> exposed;
                            for (const auto* derived : bases)
                            {
                                std::set<std::string> publicUsing;
                                for (const auto* member : derived->decls())
                                {
                                    if (const auto* usingDeclaration = llvm::dyn_cast<clang::UsingDecl>(member);
                                        usingDeclaration && usingDeclaration->getAccess() == clang::AS_public)
                                    {
                                        publicUsing.insert(usingDeclaration->getNameAsString());
                                    }
                                }
                                for (const clang::CXXBaseSpecifier& base : derived->bases())
                                {
                                    const auto* baseRecord = base.getType()->getAsCXXRecordDecl();
                                    if (base.getAccessSpecifier() != clang::AS_public || !baseRecord)
                                    {
                                        continue;
                                    }
                                    baseRecord = baseRecord->getDefinition();
                                    if (!baseRecord || baseRecord->isDependentContext() ||
                                        std::find(next.begin(), next.end(), baseRecord) != next.end())
                                    {
                                        continue;
                                    }
                                    next.push_back(baseRecord);
                                    for (const auto* field : baseRecord->fields())
                                    {
                                        owners[field->getNameAsString()].insert(baseRecord);
                                    }
                                    // X2: with its member templates whose parameters all have defaults. / Con sus
                                    //     plantillas miembro de parametros por defecto.
                                    std::vector<const clang::CXXMethodDecl*> baseMethods(baseRecord->method_begin(),
                                                                                         baseRecord->method_end());
                                    for (const auto* specialization : defaultedMemberSpecializations(*baseRecord, sema))
                                    {
                                        baseMethods.push_back(specialization);
                                    }
                                    for (const auto* method : baseMethods)
                                    {
                                        if (method->isImplicit())
                                        {
                                            continue;
                                        }
                                        owners[method->getNameAsString()].insert(baseRecord);
                                        const bool usingExposed = method->getAccess() == clang::AS_protected &&
                                                                  publicUsing.contains(method->getNameAsString());
                                        const bool protectedVirtual =
                                            method->getAccess() == clang::AS_protected && method->isVirtual();
                                        if (method->isDependentContext() ||
                                            (method->isStatic() && method->getAccess() != clang::AS_public) ||
                                            method->getDescribedFunctionTemplate() || method->isDeleted() ||
                                            (method->getAccess() != clang::AS_public && !usingExposed &&
                                             !protectedVirtual) ||
                                            llvm::isa<clang::CXXConstructorDecl>(method) ||
                                            llvm::isa<clang::CXXDestructorDecl>(method))
                                        {
                                            continue;
                                        }
                                        if (usingExposed)
                                        {
                                            exposed.insert(method);
                                        }
                                        overloads[method->getNameAsString()].push_back(method);
                                    }
                                }
                            }
                            for (const auto& [name, methods] : overloads)
                            {
                                if (hidden.contains(name) || owners[name].size() != 1)
                                {
                                    continue;
                                }
                                // Two subobjects of the declaring base (a non-virtual diamond) make the call
                                // ambiguous in C++. / Dos subobjetos de la base declarante la hacen ambigua.
                                clang::CXXBasePaths paths(true, true, false);
                                if (!cppRecord->isDerivedFrom(methods.front()->getParent(), paths))
                                {
                                    continue;
                                }
                                const bool ambiguousBase = paths.isAmbiguous(astContext.getCanonicalType(
                                    astContext.getCanonicalTagType(methods.front()->getParent())));
                                for (const auto* method : methods)
                                {
                                    if (ambiguousBase && !method->isStatic())
                                    {
                                        continue;
                                    }
                                    auto inherited = captureMethod(method);
                                    const auto usr = declarationUsr(method);
                                    if (!usr)
                                    {
                                        continue;
                                    }
                                    inherited.inherited = true;
                                    if (exposed.contains(method))
                                    {
                                        inherited.access = CppAccess::Public; // UD1
                                    }
                                    if (!inherited.isStatic)
                                    {
                                        inherited.dllImport = false;
                                        inherited.dispatchSymbol = cppMemberThunkSymbol(*recordUsr, *usr);
                                    }
                                    // EN: ID1. An inherited public method with default arguments is called with fewer
                                    //     arguments too (`body->activate()` for btCollisionObject::activate(bool =
                                    //     false) on a btRigidBody*): one member adapter of the derived record per
                                    //     number of written arguments, as for the record's own methods (T19-006).
                                    // ES: ID1. Un metodo publico heredado con argumentos predeterminados tambien se
                                    //     llama con menos argumentos: un adaptador de miembro del record derivado por
                                    //     cada numero de argumentos escritos, como los metodos propios (T19-006).
                                    const bool inheritedByValueParam =
                                        inherited.kind == CppMethodKind::Method && !inherited.variadic &&
                                        inherited.refQualifier == CppMethodRefQualifier::None &&
                                        std::any_of(method->param_begin(), method->param_end(),
                                                    [](const clang::ParmVarDecl* p)
                                                    {
                                                        return cppNonTrivialRecordValue(p->getType());
                                                    });
                                    const auto adaptInheritedByValue =
                                        [&](CppMethodDeclaration& target, std::size_t arity)
                                    {
                                        std::vector<clang::QualType> paramTypes;
                                        paramTypes.reserve(arity);
                                        for (std::size_t idx = 0; idx < arity && idx < method->getNumParams(); ++idx)
                                        {
                                            auto type = method->getParamDecl(static_cast<unsigned>(idx))->getType();
                                            if (cppNonTrivialRecordValue(type))
                                            {
                                                type = cppByValueAdapterType(astContext, type);
                                                auto& param = target.parameters[idx];
                                                param.typeSpelling = type.getAsString();
                                                param.canonicalTypeSpelling = type.getCanonicalType().getAsString();
                                                param.type = describeType(type, astContext);
                                            }
                                            paramTypes.push_back(type);
                                        }
                                        clang::FunctionProtoType::ExtProtoInfo info;
                                        if (const auto* proto = method->getType()->getAs<clang::FunctionProtoType>())
                                        {
                                            info.ExceptionSpec = proto->getExtProtoInfo().ExceptionSpec;
                                        }
                                        target.canonicalFunctionType =
                                            astContext.getFunctionType(method->getReturnType(), paramTypes, info)
                                                .getCanonicalType()
                                                .getAsString();
                                    };
                                    const auto inheritedThunkStart =
                                        inherited.kind == CppMethodKind::Method && !inherited.variadic &&
                                                inherited.refQualifier == CppMethodRefQualifier::None
                                            ? defaultArgumentThunkStart(inherited.parameters, true)
                                            : std::nullopt;
                                    if (inheritedThunkStart)
                                    {
                                        for (std::size_t arity = *inheritedThunkStart;
                                             arity < inherited.parameters.size(); ++arity)
                                        {
                                            CppMethodDeclaration thunk = inherited;
                                            thunk.parameters.resize(arity);
                                            const auto symbol = cppDefaultArgumentThunkSymbol(*recordUsr, *usr, arity);
                                            if (inherited.isStatic)
                                            {
                                                thunk.externalSymbol = symbol;
                                            }
                                            else
                                            {
                                                thunk.dispatchSymbol = symbol;
                                            }
                                            thunk.dllImport = false;
                                            thunk.isTrivial = false;
                                            thunk.clangUsr = cppDefaultArgumentThunkUsr(*usr, arity);
                                            if (inheritedByValueParam)
                                            {
                                                adaptInheritedByValue(thunk, arity);
                                            }
                                            else
                                            {
                                                thunk.canonicalFunctionType =
                                                    truncatedCanonicalFunctionType(*method, arity, astContext);
                                            }
                                            thunk.isVirtual = false;
                                            thunk.isPureVirtual = false;
                                            value.methods.push_back(std::move(thunk));
                                        }
                                        for (auto& parameter : inherited.parameters)
                                        {
                                            clearDefaultArgument(parameter);
                                        }
                                    }
                                    if (inheritedByValueParam)
                                    {
                                        const std::size_t fullArity = inherited.parameters.size();
                                        const auto symbol = cppDefaultArgumentThunkSymbol(*recordUsr, *usr, fullArity);
                                        if (inherited.isStatic)
                                        {
                                            inherited.externalSymbol = symbol;
                                        }
                                        else
                                        {
                                            inherited.dispatchSymbol = symbol;
                                        }
                                        inherited.dllImport = false;
                                        inherited.isTrivial = false;
                                        inherited.clangUsr = cppDefaultArgumentThunkUsr(*usr, fullArity);
                                        adaptInheritedByValue(inherited, fullArity);
                                        inherited.isVirtual = false;
                                        inherited.isPureVirtual = false;
                                    }
                                    value.methods.push_back(std::move(inherited));
                                }
                            }
                            for (const auto& [name, records] : owners)
                            {
                                hidden.insert(name);
                            }
                            bases = std::move(next);
                        }
                    }
                }
            }
            if ((!value.isCxx || cppUnnamedTrivial) && value.complete)
            {
                collectAnonymousCRecords(*record, astContext, value.anonymousCRecords);
                // L-051: a path into the record itself names a field by its position in value.fields. / Una ruta en el
                //     propio record nombra un campo por su posicion en value.fields.
                if (!ownFieldPosition.empty())
                {
                    for (auto& anonymous : value.anonymousCRecords)
                    {
                        if (!anonymous.carrierPath.empty() && anonymous.carrierPath.front() < ownFieldPosition.size())
                        {
                            anonymous.carrierPath.front() = ownFieldPosition[anonymous.carrierPath.front()];
                        }
                        if (anonymous.carrierPath.size() == 1)
                        {
                            for (auto& sibling : anonymous.siblingMemberIndices)
                            {
                                if (sibling < ownFieldPosition.size())
                                {
                                    sibling = ownFieldPosition[sibling];
                                }
                            }
                        }
                    }
                }
            }
            if (observed)
            {
                observed->push_back(record);
            }
            result.push_back(std::move(value));
            if (record->isCompleteDefinition())
            {
                collectRecords(*record, astContext, mangler, seen, result, bufferHashes, sema, observed,
                               deducedConstructors);
            }
        }
    }
}

bool hasReplayBuiltinOrArray(clang::QualType type, unsigned depth = 0)
{
    if (depth > 16 || type.isNull())
    {
        return false;
    }
    // T09-003: const and volatile do not change how Clang classifies a field and the replay writes them
    // back; any other qualifier keeps the record out of the replay.
    auto qualifiers = type.getLocalQualifiers();
    qualifiers.removeConst();
    qualifiers.removeVolatile();
    // T19-030: `__unaligned` changes neither the layout nor how Clang classifies a field. / `__unaligned` no cambia
    //     el layout ni como Clang clasifica un campo.
    qualifiers.removeUnaligned();
    if (qualifiers.hasQualifiers())
    {
        return false;
    }
    type = type.getLocalUnqualifiedType();
    if (const auto* array = llvm::dyn_cast<clang::ConstantArrayType>(type.getTypePtr()))
    {
        const auto& count = array->getSize();
        return count.getActiveBits() <= 32 && count.getZExtValue() > 0 && count.getZExtValue() <= 1024 &&
               hasReplayBuiltinOrArray(array->getElementType(), depth + 1);
    }
    if (const auto* alias = llvm::dyn_cast<clang::TypedefType>(type.getTypePtr()))
    {
        const auto* declaration = alias->getDecl();
        return declaration && !declaration->hasAttrs() &&
               hasReplayBuiltinOrArray(declaration->getUnderlyingType(), depth + 1);
    }
    if (llvm::isa<clang::BuiltinType>(type.getTypePtr()))
    {
        return true;
    }
    if (const auto* record = llvm::dyn_cast<clang::RecordType>(type.getTypePtr()))
    {
        return record->getDecl() && record->getDecl()->getIdentifier() && record->getDecl()->isCompleteDefinition();
    }
    return false;
}

class ClangSession final : public CppInteropSession
{
public:
    explicit ClangSession(CppSessionOptions options) : options_(std::move(options)), consumer_(diagnostics_)
    {
    }

    CppSessionState state() const noexcept override
    {
        std::lock_guard lock(mutex_);
        return state_;
    }

    std::uint64_t astGeneration() const override
    {
        std::lock_guard lock(mutex_);
        return astGeneration_;
    }

    // AB0 S6 (T103): the .pch the snippets of this session can be compiled over, or nullopt. A session opened over
    //     a .pch (options_.precompiledHeaderPath: the indexed materialization) already compiles every snippet as
    //     `-include-pch <pch>` + source_ (the small consumer buffer plus accepted wrappers) + snippet, so that .pch
    //     counts. Otherwise only a .pch built from the current source_ at the current generation (T104) counts.
    std::optional<std::filesystem::path> snippetPchLocked() const
    {
        std::error_code ec;
        if (options_.precompiledHeaderPath && !options_.precompiledHeaderPath->empty() &&
            std::filesystem::is_regular_file(*options_.precompiledHeaderPath, ec) && !ec)
        {
            return *options_.precompiledHeaderPath;
        }
        if (!snippetPch_ || snippetPch_->generation != astGeneration_)
        {
            return std::nullopt;
        }
        const auto digest = basic::sha256(
            std::span<const std::uint8_t>(reinterpret_cast<const std::uint8_t*>(source_.data()), source_.size()));
        if (digest != snippetPch_->sourceDigest || !std::filesystem::is_regular_file(snippetPch_->path, ec) || ec)
        {
            return std::nullopt;
        }
        return snippetPch_->path;
    }

    // AB0 S6 (T104): builds the missing .pch from source_ with emitClangPrecompiledHeader (ClangSessionAction.cpp:
    //     copy of the options without a .pch, `-x c-header`/`c++-header`, temporary file and atomic rename) into
    //     `directory` (the index directory of the session), named after the digest of source_. On failure the
    //     snippet keeps the current path and `cpp.snippet.fallback` counts it. Not called by the snippet sites yet
    //     (bounded option, AB0-results.md T104-T112).
    bool ensureSnippetPchLocked(const std::filesystem::path& directory, bool allowReuse = true) const
    {
        if (snippetPchLocked())
        {
            return true;
        }
        if (directory.empty() || source_.empty())
        {
            basic::PhaseCounters::add("cpp.snippet.fallback");
            return false;
        }
        const auto digest = basic::sha256(
            std::span<const std::uint8_t>(reinterpret_cast<const std::uint8_t*>(source_.data()), source_.size()));
        // EN: Adapter snippets and their PCH must use the same RTTI setting as the C++ session.
        // ES: Los adaptadores y su PCH deben usar la misma configuracion RTTI que la sesion C++.
        CppSessionOptions pchOptions = options_;
        pchOptions.precompiledHeaderPath.reset();
        // AB0 V1 (C2): the file is named after source_ and the configuration identity of the options it is built
        //     with (target, language, flags, include paths, macros), so a later run of the same session finds it
        //     and a run with other options does not. Header contents are not in the name: Clang checks them when
        //     the .pch is loaded (-Xclang -fmodules-validate-system-headers), and a stale one is rebuilt once.
        std::string nameInput = source_;
        nameInput.push_back('\0');
        nameInput += cppSessionConfigurationIdentity(pchOptions);
        const auto nameDigest = basic::sha256(
            std::span<const std::uint8_t>(reinterpret_cast<const std::uint8_t*>(nameInput.data()), nameInput.size()));
        const auto path = directory / ("snippet-pch-" + basic::sha256Hex(nameDigest).substr(0, 16) + ".pch");
        // AB0 V1 (C2): built by an earlier run of this project (obj\nativesharp\cpp-cache). Building it costs about
        //     as much as parsing source_ once, so a .pch built in every run never paid for itself.
        std::error_code existing;
        if (allowReuse && std::filesystem::is_regular_file(path, existing) && !existing)
        {
            snippetPch_ = SnippetPch{path, digest, astGeneration_, true};
            basic::PhaseCounters::add("cpp.snippet.pch-reused");
            return true;
        }
        // AB0 V1 (C2): the .pch records its main buffer by name, size and time. The adapter unit compiled over it
        //     is a different buffer under inputPath_, so a .pch built under that same name is refused as "modified
        //     since the precompiled header was built". It is built under its own name in the same directory, which
        //     keeps the quoted includes of source_ resolving where they did (as CppBasePrecompiledHeader does).
        pchOptions.input = CppBufferInput{snippetPchInputPathLocked(), source_};
        std::string error;
        if (!emitClangPrecompiledHeader(pchOptions, path, error))
        {
            basic::PhaseCounters::add("cpp.snippet.fallback");
            return false;
        }
        snippetPch_ = SnippetPch{path, digest, astGeneration_, false};
        basic::PhaseCounters::add("cpp.snippet.pch-built");
        return true;
    }

    // AB0 V1 (C2): the name the snippet .pch gives its main buffer: beside inputPath_, so the quoted includes
    //     of source_ resolve where they did, and different from it, so the adapter unit (another buffer under
    //     inputPath_) is not taken for a modified copy of the .pch's input.
    std::filesystem::path snippetPchInputPathLocked() const
    {
        const std::filesystem::path sessionPath(std::u8string(inputPath_.begin(), inputPath_.end()));
        return sessionPath.parent_path() / "nsc-snippet-pch.h";
    }

    // AB0 V1 (C2): `base` with the main buffer of the snippet .pch laid over it. That buffer exists only in
    //     memory (emitClangPrecompiledHeader gives it time 0), and Clang opens the input files a .pch names when
    //     it loads it: without the same name, size and time it reports the .pch as malformed. source_ is what
    //     the .pch was built from (snippetPchCoversSourceLocked), so the same text is offered again.
    llvm::IntrusiveRefCntPtr<llvm::vfs::FileSystem>
    withSnippetPchInputLocked(llvm::IntrusiveRefCntPtr<llvm::vfs::FileSystem> base) const
    {
        auto overlay = llvm::makeIntrusiveRefCnt<llvm::vfs::OverlayFileSystem>(std::move(base));
        auto memory = llvm::makeIntrusiveRefCnt<llvm::vfs::InMemoryFileSystem>();
        overlay->pushOverlay(memory);
        memory->addFile(utf8(snippetPchInputPathLocked()), 0,
                        llvm::MemoryBuffer::getMemBufferCopy(llvm::StringRef(source_.data(), source_.size())));
        return overlay;
    }

    // AB0 V1 (C2): true when snippetPch_ was built from exactly this source_, so a snippet compiled with
    //     `-include-pch <that pch>` already holds every declaration of source_ and does not need its text
    //     again. The .pch of an indexed materialization does not qualify: source_ is then the small consumer
    //     buffer plus the accepted wrappers, which that .pch does not carry.
    bool snippetPchCoversSourceLocked() const
    {
        if (!snippetPch_ || snippetPch_->generation != astGeneration_ || source_.empty())
        {
            return false;
        }
        std::error_code ec;
        if (!std::filesystem::is_regular_file(snippetPch_->path, ec) || ec)
        {
            return false;
        }
        const auto digest = basic::sha256(
            std::span<const std::uint8_t>(reinterpret_cast<const std::uint8_t*>(source_.data()), source_.size()));
        return digest == snippetPch_->sourceDigest;
    }

    // AB0 V1 (C2): the directory this session keeps its snippet .pch in, as the options carry it: the
    //     project-local C++ cache, beside the .nscppidx of the same session. Empty (a session opened
    //     without a cache) turns the reuse off and the snippets keep parsing the text of source_.
    const std::filesystem::path& snippetPchDirectoryLocked() const
    {
        static const std::filesystem::path none;
        if (options_.snippetCacheDirectory.empty())
        {
            return none;
        }
        if (!snippetPchDirectoryReady_)
        {
            std::error_code ec;
            std::filesystem::create_directories(options_.snippetCacheDirectory, ec);
            snippetPchDirectoryReady_ = !ec || std::filesystem::is_directory(options_.snippetCacheDirectory, ec);
            if (!snippetPchDirectoryReady_)
            {
                return none;
            }
        }
        return options_.snippetCacheDirectory;
    }

    // AB0 V1 (C2): makes sure the snippet .pch of this session exists, when one was asked for. True means a
    //     snippet may be compiled over it instead of over the text of source_.
    bool prepareSnippetPchLocked() const
    {
        const std::filesystem::path& directory = snippetPchDirectoryLocked();
        if (directory.empty())
        {
            return false;
        }
        if (snippetPchCoversSourceLocked())
        {
            return true;
        }
        if (!ensureSnippetPchLocked(directory))
        {
            return false;
        }
        return snippetPchCoversSourceLocked();
    }

    // AB0 V1 (C2): when the snippet .pch in use was reused from an earlier run and Clang refused a unit over it
    //     (a header changed since, another Clang build), it is built again from source_ in place. True when a
    //     fresh .pch now covers source_ and the unit is worth parsing once more.
    bool rebuildReusedSnippetPchLocked() const
    {
        if (!snippetPch_ || !snippetPch_->reused)
        {
            return false;
        }
        const std::filesystem::path& directory = snippetPchDirectoryLocked();
        if (directory.empty())
        {
            return false;
        }
        snippetPch_.reset();
        basic::PhaseCounters::add("cpp.snippet.pch-rebuilt");
        if (!ensureSnippetPchLocked(directory, false))
        {
            return false;
        }
        return snippetPchCoversSourceLocked();
    }

    // EN: AB0 V1 (C2 for the probes): the read-only snippet units (the macro probes of initialize, and the macro and
    //     constant evaluations after it) compile source_ plus a few lines, and each one used to parse every header
    //     of the session again. They compile instead over a .pch of originalSource_, the text the session was
    //     opened with, which source_ always starts with. It is built on another thread while initialize parses
    //     the same text, with the options of the session as they are (RTTI included, so the units keep their own
    //     arguments) and under its own main-buffer name, as the adapter .pch is. The rest of source_ and the
    //     snippet become the main buffer after a `#line` that gives them the line numbers they had in the whole
    //     text, since the probes tell their lines apart by number. Units that replace the session's AST keep
    //     parsing the text.
    // ES: AB0 V1 (C2 para los sondeos): las unidades de snippet de solo lectura compilan source_ mas unas lineas, y
    //     cada una volvia a analizar todos los encabezados. Ahora compilan sobre un .pch de originalSource_, que
    //     source_ siempre tiene al inicio, construido en otro hilo mientras initialize analiza el mismo texto. El
    //     resto de source_ y el snippet van tras un `#line` que les deja los numeros de linea que tenian.
    std::filesystem::path probePchInputPathLocked() const
    {
        const std::filesystem::path sessionPath(std::u8string(inputPath_.begin(), inputPath_.end()));
        return sessionPath.parent_path() / "nsc-probe-pch.h";
    }

    // AB0 V1: starts the .pch of the probes, or takes the one an earlier run of this project left in the cache.
    void startProbePchLocked()
    {
        if (options_.precompiledHeaderPath && !options_.precompiledHeaderPath->empty())
        {
            return;
        }
        const std::filesystem::path& directory = snippetPchDirectoryLocked();
        if (directory.empty() || originalSource_.empty())
        {
            return;
        }
        CppSessionOptions pchOptions = options_;
        pchOptions.precompiledHeaderPath.reset();
        pchOptions.input = CppBufferInput{probePchInputPathLocked(), originalSource_};
        std::string nameInput = originalSource_;
        nameInput.push_back('\0');
        nameInput += cppSessionConfigurationIdentity(pchOptions);
        const auto nameDigest = basic::sha256(
            std::span<const std::uint8_t>(reinterpret_cast<const std::uint8_t*>(nameInput.data()), nameInput.size()));
        probePchPath_ = directory / ("snippet-probe-" + basic::sha256Hex(nameDigest).substr(0, 16) + ".pch");
        probePchOptions_ = pchOptions;
        std::error_code existing;
        if (std::filesystem::is_regular_file(probePchPath_, existing) && !existing)
        {
            probePchReused_ = true;
            basic::PhaseCounters::add("cpp.snippet.probe-pch-reused");
            return;
        }
        probePchBuild_ = std::async(std::launch::async,
                                    [pchOptions, path = probePchPath_]()
                                    {
                                        std::string error;
                                        return emitClangPrecompiledHeader(pchOptions, path, error);
                                    })
                             .share();
    }

    // AB0 V1: compiles `rest` (what follows originalSource_ in a probe) over the .pch of the probes.
    std::unique_ptr<clang::ASTUnit> runOverProbePchLocked(std::string_view rest, std::vector<std::string> arguments,
                                                          clang::DiagnosticConsumer* consumer) const
    {
        llvm::IntrusiveRefCntPtr<llvm::vfs::FileSystem> filesystem(llvm::vfs::createPhysicalFileSystem().release());
        if (filesystem->setCurrentWorkingDirectory(utf8(options_.workingDirectory)))
        {
            return nullptr;
        }
        arguments.push_back("-include-pch");
        arguments.push_back(utf8(probePchPath_));
        // As for the adapter .pch: a header changed since the .pch was built, system headers included, refuses it.
        arguments.push_back("-Xclang");
        arguments.push_back("-fmodules-validate-system-headers");
        const auto firstLine = std::count(originalSource_.begin(), originalSource_.end(), '\n') + 1;
        std::string code = "#line " + std::to_string(firstLine) + "\n";
        code.append(rest);
        // The main buffer of the .pch exists only in memory: offered again under its name, as for the adapters.
        auto overlay = llvm::makeIntrusiveRefCnt<llvm::vfs::OverlayFileSystem>(std::move(filesystem));
        auto memory = llvm::makeIntrusiveRefCnt<llvm::vfs::InMemoryFileSystem>();
        overlay->pushOverlay(memory);
        memory->addFile(
            utf8(probePchInputPathLocked()), 0,
            llvm::MemoryBuffer::getMemBufferCopy(llvm::StringRef(originalSource_.data(), originalSource_.size())));
        return detail::runClangSessionAction(code, arguments, inputPath_, utf8(options_.driverReferencePath), consumer,
                                             std::move(overlay), CppCancellationToken{});
    }

    // AB0 V1: whether the probes may use the .pch: built (waits for the build), and loaded once without an error.
    //     A reused one that Clang refuses is built again once; any other failure leaves the probes on the text.
    bool probePchReadyLocked() const
    {
        if (probePchState_ != 0)
        {
            return probePchState_ > 0;
        }
        probePchState_ = -1;
        if (probePchPath_.empty())
        {
            return false;
        }
        bool built = true;
        if (probePchBuild_.valid())
        {
            built = probePchBuild_.get();
            probePchBuild_ = {};
            if (built)
            {
                basic::PhaseCounters::add("cpp.snippet.probe-pch-built");
            }
        }
        const auto loads = [this]()
        {
            std::vector<CppSessionDiagnostic> diagnostics;
            detail::DiagnosticCollector collector(diagnostics);
            auto unit = runOverProbePchLocked({}, detail::buildClangInvocationArguments(options_), &collector);
            return unit && !unit->getDiagnostics().hasErrorOccurred();
        };
        if (built && loads())
        {
            probePchState_ = 1;
            return true;
        }
        if (built && probePchReused_)
        {
            basic::PhaseCounters::add("cpp.snippet.probe-pch-rebuilt");
            std::string error;
            if (emitClangPrecompiledHeader(probePchOptions_, probePchPath_, error) && loads())
            {
                probePchState_ = 1;
                return true;
            }
        }
        basic::PhaseCounters::add("cpp.snippet.probe-pch-unusable");
        return false;
    }

    // AB0 V1: one read-only probe unit. `code` is source_ plus the probe's lines; over the .pch when it covers the
    //     start of `code`, otherwise (or when Clang fails to load it: a fatal error) as before, over the whole text.
    //     `diagnostics` is the probe's own list, emptied before the text is parsed again.
    std::unique_ptr<clang::ASTUnit> runSourceProbeLocked(const std::string& code,
                                                         const std::vector<std::string>& arguments,
                                                         clang::DiagnosticConsumer* consumer,
                                                         std::vector<CppSessionDiagnostic>* diagnostics) const
    {
        const std::string_view text(code);
        if (!originalSource_.empty() && text.starts_with(originalSource_) && probePchReadyLocked())
        {
            auto unit = runOverProbePchLocked(text.substr(originalSource_.size()), arguments, consumer);
            if (unit && !unit->getDiagnostics().hasFatalErrorOccurred())
            {
                basic::PhaseCounters::add("cpp.snippet.probe-over-pch");
                return unit;
            }
            basic::PhaseCounters::add("cpp.snippet.probe-pch-fallback");
            probePchState_ = -1;
            if (diagnostics != nullptr)
            {
                diagnostics->clear();
            }
        }
        llvm::IntrusiveRefCntPtr<llvm::vfs::FileSystem> filesystem(llvm::vfs::createPhysicalFileSystem().release());
        if (filesystem->setCurrentWorkingDirectory(utf8(options_.workingDirectory)))
        {
            return nullptr;
        }
        return detail::runClangSessionAction(code, arguments, inputPath_, utf8(options_.driverReferencePath), consumer,
                                             std::move(filesystem), CppCancellationToken{});
    }

    // AB0 S6 (T105-T112): one snippet compilation at `site`: counted, and counted as one that a .pch could serve
    //     (`cpp.snippet.pch-ready`) or as one that has to keep parsing source_ (`cpp.snippet.fallback`).
    void noteSnippetSiteLocked(std::string_view site) const
    {
        basic::PhaseCounters::add("cpp.snippet.sites");
        basic::PhaseCounters::add("cpp.snippet.site." + std::string(site));
        basic::PhaseCounters::add(snippetPchLocked() ? "cpp.snippet.pch-ready" : "cpp.snippet.fallback");
    }

    // AB0 S4 (T094): the index of ast_'s context, current for its state now (rebuilt only when the key changed).
    CppVagueLinkageIndex& vagueLinkageIndexLocked() const
    {
        vagueLinkageIndex_.refresh(ast_->getASTContext(), astGeneration_);
        return vagueLinkageIndex_;
    }

    CppSessionOptions optionsSnapshot() const override
    {
        std::lock_guard lock(mutex_);
        return options_;
    }

    std::vector<CppSessionDiagnostic> diagnosticsSnapshot() const override
    {
        std::lock_guard lock(mutex_);
        return diagnostics_;
    }

    std::optional<bool> microsoftVolatileSemantics() const override
    {
        std::lock_guard lock(mutex_);
        if (!ast_)
        {
            return std::nullopt;
        }
        return ast_->getASTContext().getLangOpts().MSVolatile;
    }

    std::optional<std::size_t> topLevelDeclarationCount() const override
    {
        std::lock_guard lock(mutex_);
        if (!ast_)
        {
            return std::nullopt;
        }
        const auto* unit = ast_->getASTContext().getTranslationUnitDecl();
        return static_cast<std::size_t>(std::distance(unit->decls_begin(), unit->decls_end()));
    }

    std::optional<std::vector<CppFunctionDeclaration>> freeFunctionsSnapshot() const override
    {
        auto shared = freeFunctionsSnapshotShared();
        if (!shared)
        {
            return std::nullopt;
        }
        return *shared;
    }

    std::shared_ptr<const std::vector<CppFunctionDeclaration>> freeFunctionsSnapshotShared() const override
    {
        std::lock_guard lock(mutex_);
        if (state_ == CppSessionState::Closed)
        {
            return nullptr;
        }
        if (cache_.freeFunctions)
        {
            return cache_.freeFunctions;
        }
        if (!ast_)
        {
            return nullptr;
        }
        clang::ASTContext& context = ast_->getASTContext();
        std::unique_ptr<clang::MangleContext> mangler(createSessionMangleContext(context));
        std::vector<CppFunctionDeclaration> result;
        std::set<const clang::FunctionDecl*> seen;
        llvm::LLVMContext llvmContext;
        std::unique_ptr<clang::CodeGenerator> ownedGenerator;
        bool generatorAttempted = false;
        bool generatorFailed = false;
        const std::function<clang::CodeGenerator*()> ensureGenerator = [&]() -> clang::CodeGenerator*
        {
            if (!generatorAttempted)
            {
                generatorAttempted = true;
                ownedGenerator = clang::CreateLLVMCodeGen(
                    ast_->getDiagnostics(), "nsc.regcall.symbol", ast_->getVirtualFileSystemPtr(),
                    ast_->getHeaderSearchOpts(), ast_->getPreprocessorOpts(), ast_->getCodeGenOpts(), llvmContext);
                if (ownedGenerator)
                {
                    ownedGenerator->Initialize(context);
                }
                else
                {
                    generatorFailed = true;
                }
            }
            return ownedGenerator.get();
        };
        collectFreeFunctions(*context.getTranslationUnitDecl(), context, *mangler, ensureGenerator, seen, result,
                             &functionSpecializationNames_);
        if (generatorFailed)
        {
            return nullptr;
        }
        if (context.getLangOpts().CPlusPlus)
        {
            collectMemberOperators(*context.getTranslationUnitDecl(), context, result,
                                   ast_->hasSema() ? &postParseSema() : nullptr);
        }
        // VO1: the vector operator helpers are the global operators they stand for.
        for (auto& value : result)
        {
            if (!value.name.starts_with("__nsc_vec_op_"))
            {
                continue;
            }
            static constexpr std::pair<std::string_view, std::string_view> spellings[] = {
                {"Addition", "+"},   {"Subtraction", "-"}, {"Multiply", "*"},   {"Division", "/"},
                {"BitwiseAnd", "&"}, {"BitwiseOr", "|"},   {"ExclusiveOr", "^"}};
            const std::string_view rest = std::string_view(value.name).substr(13);
            for (const auto& [name, token] : spellings)
            {
                if (rest.starts_with(name) && rest.substr(name.size()).starts_with("__"))
                {
                    value.name = "operator" + std::string(token);
                    value.qualifiedName = value.name;
                    value.alternateQualifiedNames.clear();
                    break;
                }
            }
        }
        // EN: X2. In C++20 `a != b` is `!(a == b)` when no `!=` takes those operands; a free `operator==` (std's
        //     basic_string one, a deduced specialization included) also publishes a `!=` whose adapter negates it.
        // ES: X2. En C++20 `a != b` es `!(a == b)` si ningun `!=` toma esos operandos; un `operator==` libre tambien
        //     publica un `!=` cuyo adaptador lo niega.
        if (context.getLangOpts().CPlusPlus20)
        {
            std::set<std::string> inequalities;
            for (const auto& value : result)
            {
                if (value.name == "operator!=")
                {
                    inequalities.insert(value.canonicalFunctionType);
                }
            }
            std::vector<CppFunctionDeclaration> rewritten;
            for (const auto& value : result)
            {
                if (value.name != "operator==" || value.parameters.size() != 2 || !value.clangUsr ||
                    value.clangUsr->find("#rewritten-ne") != std::string::npos ||
                    value.clangUsr->find("#member-template") != std::string::npos || !value.externalSymbol ||
                    std::string_view(*value.externalSymbol).starts_with(cppMemberThunkPrefix) ||
                    (value.canonicalReturnTypeSpelling != "bool" && value.canonicalReturnTypeSpelling != "_Bool") ||
                    inequalities.contains(value.canonicalFunctionType))
                {
                    continue;
                }
                CppFunctionDeclaration inequality = value;
                inequality.name = "operator!=";
                const auto separator = value.qualifiedName.rfind("::");
                inequality.qualifiedName = separator == std::string::npos
                                               ? inequality.name
                                               : value.qualifiedName.substr(0, separator + 2) + inequality.name;
                inequality.clangUsr = *value.clangUsr + "#rewritten-ne";
                inequality.externalSymbol = cppMemberOperatorSymbol("#free-ne", *value.clangUsr);
                inequality.alternateQualifiedNames.clear();
                // The adapter is no specialization of its own. / El adaptador no es una especializacion propia.
                inequality.templateSpecialization = {};
                rewritten.push_back(std::move(inequality));
            }
            for (auto& value : rewritten)
            {
                result.push_back(std::move(value));
            }
            // EN: X2. `a < b` (and `<=`, `>`, `>=`) is `(a <=> b) < 0` when no such operator takes those operands;
            //     a free `operator<=>` publishes them, each adapter comparing its result with 0.
            // ES: X2. `a < b` es `(a <=> b) < 0` si ningun operador asi toma esos operandos; un `operator<=>` libre
            //     los publica, cada adaptador compara su resultado con 0.
            std::set<std::pair<std::string, std::string>> relationals;
            for (const auto& value : result)
            {
                relationals.emplace(value.name, value.canonicalFunctionType);
            }
            std::vector<CppFunctionDeclaration> comparisons;
            for (const auto& value : result)
            {
                if (value.name != "operator<=>" || value.parameters.size() != 2 || !value.clangUsr ||
                    value.clangUsr->find("#rewritten") != std::string::npos || !value.externalSymbol ||
                    std::string_view(*value.externalSymbol).starts_with(cppMemberThunkPrefix))
                {
                    continue;
                }
                for (const std::string_view spelling : {"<", "<=", ">", ">="})
                {
                    const std::string name = "operator" + std::string(spelling);
                    if (relationals.contains({name, value.canonicalFunctionType}))
                    {
                        continue;
                    }
                    CppFunctionDeclaration comparison = value;
                    comparison.name = name;
                    const auto separator = value.qualifiedName.rfind("::");
                    comparison.qualifiedName =
                        separator == std::string::npos ? name : value.qualifiedName.substr(0, separator + 2) + name;
                    comparison.clangUsr = *value.clangUsr + "#rewritten" + std::string(spelling);
                    comparison.externalSymbol =
                        cppMemberOperatorSymbol("#free-rel" + std::string(spelling), *value.clangUsr);
                    comparison.alternateQualifiedNames.clear();
                    comparison.templateSpecialization = {};
                    comparison.returnTypeSpelling = "bool";
                    comparison.canonicalReturnTypeSpelling = "bool";
                    comparison.returnType = describeType(context.BoolTy, context);
                    comparisons.push_back(std::move(comparison));
                }
            }
            for (auto& value : comparisons)
            {
                result.push_back(std::move(value));
            }
        }
        addAlternateFunctionNames(context, result, macroNamespaceAliases(ast_->getPreprocessor(), context)); // NM3
        // EN: T19-039. A C operator of a `_Complex` carrier is reported as the C++ operator it stands for
        //     (`operator*`), so NativeSharp demands it from an expression as it demands a C++ free operator; it
        //     links by its own C name, as a macro wrapper does (cMacroWrapper).
        // ES: T19-039. Un operador C de un portador `_Complex` se informa como el operador C++ que representa
        //     (`operator*`), asi que NativeSharp lo demanda desde una expresion como a un operador libre C++;
        //     enlaza por su propio nombre C, como un envoltorio de macro (cMacroWrapper).
        if (!context.getLangOpts().CPlusPlus)
        {
            for (auto& value : result)
            {
                // T19-039: every conversion shares one name, demanded once per unit. / Todas las conversiones
                //     comparten un nombre, demandado una vez por unidad.
                // T19-039: `op=` keeps one name per operator. / `op=` conserva un nombre por operador.
                if (value.name.starts_with("__nsc_complex_as_"))
                {
                    const auto end = value.name.find("__", 17);
                    if (end == std::string::npos)
                    {
                        continue;
                    }
                    value.cMacroWrapper = value.name;
                    value.name = value.name.substr(0, end);
                    value.qualifiedName = value.name;
                    continue;
                }
                if (value.name.starts_with("__nsc_complex_cv__"))
                {
                    value.cMacroWrapper = value.name;
                    value.name = "__nsc_complex_cv";
                    value.qualifiedName = value.name;
                    continue;
                }
                if (!value.name.starts_with("__nsc_complex_op_"))
                {
                    continue;
                }
                static const std::pair<std::string_view, std::string_view> spellings[] = {
                    {"Addition__", "+"},  {"Subtraction__", "-"}, {"Multiply__", "*"},      {"Division__", "/"},
                    {"Equality__", "=="}, {"Inequality__", "!="}, {"UnaryNegation__", "-"}, {"UnaryPlus__", "+"}};
                const std::string_view rest = std::string_view(value.name).substr(17);
                for (const auto& [prefix, spelling] : spellings)
                {
                    if (rest.starts_with(prefix))
                    {
                        value.cMacroWrapper = value.name;
                        value.name = "operator" + std::string(spelling);
                        value.qualifiedName = value.name;
                        break;
                    }
                }
            }
        }
        // L-057: a builtin is imported as its wrapper, under its own name. / Un builtin se importa como su
        //     envoltorio, con su propio nombre.
        if (!builtinWrapped_.empty())
        {
            std::erase_if(result,
                          [&](const CppFunctionDeclaration& value)
                          {
                              return value.cMacroWrapper.empty() && builtinWrapped_.contains(value.name);
                          });
            for (auto& value : result)
            {
                if (value.name.starts_with("__nsc_builtin__") && value.cMacroWrapper.empty())
                {
                    value.cMacroWrapper = value.name;
                    value.name = value.name.substr(15);
                    value.qualifiedName = value.name;
                }
            }
        }
        // T19-003: a macro wrapper is imported under the macro's name. / Un envoltorio se importa con el nombre de
        //     la macro.
        for (auto& value : result)
        {
            if (const auto found = macroOfWrapper_.find(value.name); found != macroOfWrapper_.end())
            {
                const auto& references = macroWrapperReferences_[value.name];
                for (std::size_t index = 0; index < value.parameters.size() && index < references.size(); ++index)
                {
                    value.parameters[index].cMacroReference = references[index];
                }
                value.cMacroWrapper = value.name;
                value.name = found->second;
                value.qualifiedName = found->second;
            }
        }
        // T19-003: a macro expansion session reports only its wrappers. / Solo sus envoltorios.
        if (options_.macroExpansionOnly)
        {
            std::erase_if(result,
                          [](const CppFunctionDeclaration& value)
                          {
                              return value.cMacroWrapper.empty();
                          });
        }
        // T06-05: merge decoupled macro wrappers collected without replacing ast_.
        if (!acceptedMacroWrappers_.empty())
        {
            std::unordered_set<std::string_view> existingWrappers;
            for (const auto& value : result)
            {
                if (!value.cMacroWrapper.empty())
                {
                    existingWrappers.insert(value.cMacroWrapper);
                }
            }
            for (const auto& wrapper : acceptedMacroWrappers_)
            {
                if (!existingWrappers.contains(wrapper.wrapperName))
                {
                    result.push_back(wrapper.declaration);
                }
            }
        }
        cache_.freeFunctions = std::make_shared<const std::vector<CppFunctionDeclaration>>(std::move(result));
        return cache_.freeFunctions;
    }

    std::optional<abi_plan::Plan> cFunctionAbiPlan(std::string_view name, std::string_view canonicalType) const override
    {
        std::lock_guard lock(mutex_);
        if (!ast_ || name.empty() || canonicalType.empty())
        {
            return std::nullopt;
        }
        auto& context = ast_->getASTContext();
        if (context.getLangOpts().CPlusPlus)
        {
            return std::nullopt;
        }
        const clang::FunctionDecl* match = nullptr;
        // AB0 S4 (T097): only the top-level declarations named `name`, in order, from the session index; the
        //     loop below still rejects every other name, so the match is the same.
        for (const auto* declaration : vagueLinkageIndexLocked().topLevelNamed(name))
        {
            const auto* candidate = llvm::dyn_cast<clang::FunctionDecl>(declaration);
            // C3-08: also a `static inline` definition, whose plan its link wrapper keeps. / Tambien una definicion
            //     `static inline`, cuyo plan conserva su envoltorio de enlace.
            if (!candidate || candidate->isImplicit() ||
                (!candidate->isExternallyVisible() &&
                 !(candidate->getStorageClass() == clang::SC_Static && candidate->isInlineSpecified())) ||
                candidate->getNameAsString() != name || candidate->isDependentContext())
            {
                continue;
            }
            candidate = candidate->getMostRecentDecl();
            if (candidate->getType().getCanonicalType().getAsString() != canonicalType)
            {
                continue;
            }
            if (match && match->getCanonicalDecl() != candidate->getCanonicalDecl())
            {
                return std::nullopt;
            }
            match = candidate;
        }
        if (!match || !match->getType()->getAs<clang::FunctionProtoType>())
        {
            return std::nullopt;
        }
        const clang::QualType result = match->getReturnType();
        if (result.isNull() || (!result->isVoidType() && result->isIncompleteType()))
        {
            return std::nullopt;
        }
        for (const clang::ParmVarDecl* parameter : match->parameters())
        {
            if (parameter->getType().isNull() || parameter->getType()->isIncompleteType())
            {
                return std::nullopt;
            }
        }
        llvm::LLVMContext llvmContext;
        auto generator = clang::CreateLLVMCodeGen(ast_->getDiagnostics(), "nsc.c.abi.plan",
                                                  ast_->getVirtualFileSystemPtr(), ast_->getHeaderSearchOpts(),
                                                  ast_->getPreprocessorOpts(), ast_->getCodeGenOpts(), llvmContext);
        if (!generator)
        {
            return std::nullopt;
        }
        generator->Initialize(context);
        std::string error;
        return abi_plan::copyPlan(*generator, *match, error);
    }

    std::optional<abi_plan::Plan> cFunctionPointerAbiPlan(std::string_view name,
                                                          std::string_view canonicalType) const override
    {
        std::lock_guard lock(mutex_);
        if (!ast_ || name.empty() || canonicalType.empty())
        {
            return std::nullopt;
        }
        auto& context = ast_->getASTContext();
        if (context.getLangOpts().CPlusPlus)
        {
            return std::nullopt;
        }
        const clang::TypedefNameDecl* match = nullptr;
        // AB0 S4 (T097): as cFunctionAbiPlan, the top-level declarations named `name` from the session index.
        for (const auto* declaration : vagueLinkageIndexLocked().topLevelNamed(name))
        {
            const auto* candidate = llvm::dyn_cast<clang::TypedefNameDecl>(declaration);
            if (!candidate || candidate->isImplicit() || candidate->hasAttrs() ||
                candidate->getNameAsString() != name ||
                candidate->getUnderlyingType().getCanonicalType().getAsString() != canonicalType)
            {
                continue;
            }
            if (match && match->getCanonicalDecl() != candidate->getCanonicalDecl())
            {
                return std::nullopt;
            }
            match = candidate;
        }
        if (!match)
        {
            return std::nullopt;
        }
        const auto pointer = match->getUnderlyingType().getCanonicalType();
        if (pointer.hasQualifiers() || !pointer->isPointerType())
        {
            return std::nullopt;
        }
        const auto functionType = pointer->getPointeeType();
        const auto* prototype = functionType->getAs<clang::FunctionProtoType>();
        if (!prototype || prototype->isVariadic() || prototype->hasExtParameterInfos() ||
            (prototype->getCallConv() != clang::CC_X86_64SysV && prototype->getCallConv() != clang::CC_X86RegCall &&
             prototype->getCallConv() != clang::CC_PreserveNone))
        {
            return std::nullopt;
        }
        const auto resultType = prototype->getReturnType();
        if (resultType.isNull() || (!resultType->isVoidType() && resultType->isIncompleteType()))
        {
            return std::nullopt;
        }
        for (const auto type : prototype->param_types())
        {
            if (type.isNull() || type->isIncompleteType())
            {
                return std::nullopt;
            }
        }
        auto* declaration = clang::FunctionDecl::Create(
            context, context.getTranslationUnitDecl(), {}, {}, &context.Idents.get("__nsc_pointer_abi_probe"),
            functionType, context.getTrivialTypeSourceInfo(functionType), clang::SC_Extern);
        if (!declaration)
        {
            return std::nullopt;
        }
        std::vector<clang::ParmVarDecl*> parameters;
        parameters.reserve(prototype->getNumParams());
        for (const auto type : prototype->param_types())
        {
            parameters.push_back(clang::ParmVarDecl::Create(context, declaration, {}, {}, nullptr, type,
                                                            context.getTrivialTypeSourceInfo(type), clang::SC_None,
                                                            nullptr));
        }
        declaration->setParams(parameters);
        llvm::LLVMContext llvmContext;
        auto generator = clang::CreateLLVMCodeGen(ast_->getDiagnostics(), "nsc.c.pointer.abi.plan",
                                                  ast_->getVirtualFileSystemPtr(), ast_->getHeaderSearchOpts(),
                                                  ast_->getPreprocessorOpts(), ast_->getCodeGenOpts(), llvmContext);
        if (!generator)
        {
            return std::nullopt;
        }
        generator->Initialize(context);
        std::string error;
        auto plan = abi_plan::copyPlan(*generator, *declaration, error);
        if (!plan || !plan->targetTriple.starts_with("x86_64-pc-windows-msvc"))
        {
            return std::nullopt;
        }
        return plan;
    }

    std::optional<abi_plan::Plan> cppFunctionPointerAbiPlan(std::string_view qualifiedName, std::string_view usr,
                                                            std::string_view canonicalType) const override
    {
        std::lock_guard lock(mutex_);
        if (!ast_ || qualifiedName.empty() || usr.empty() || canonicalType.empty())
        {
            return std::nullopt;
        }
        auto& context = ast_->getASTContext();
        if (!context.getLangOpts().CPlusPlus)
        {
            return std::nullopt;
        }
        const clang::TypedefNameDecl* match = nullptr;
        bool ambiguous = false;
        std::function<void(const clang::DeclContext&)> visit = [&](const clang::DeclContext& declarations)
        {
            for (const auto* declaration : declarations.decls())
            {
                if (const auto* nested = llvm::dyn_cast<clang::NamespaceDecl>(declaration))
                {
                    visit(*nested);
                    continue;
                }
                if (const auto* linkage = llvm::dyn_cast<clang::LinkageSpecDecl>(declaration))
                {
                    visit(*linkage);
                    continue;
                }
                const auto* candidate = llvm::dyn_cast<clang::TypedefNameDecl>(declaration);
                if (!candidate || candidate->isImplicit() || candidate->hasAttrs() ||
                    candidate->getQualifiedNameAsString() != qualifiedName ||
                    candidate->getUnderlyingType().getCanonicalType().getAsString() != canonicalType ||
                    declarationUsr(candidate) != std::optional<std::string>(std::string(usr)))
                {
                    continue;
                }
                if (match && match->getCanonicalDecl() != candidate->getCanonicalDecl())
                {
                    ambiguous = true;
                }
                match = candidate;
            }
        };
        visit(*context.getTranslationUnitDecl());
        if (!match || ambiguous)
        {
            return std::nullopt;
        }
        const auto pointer = match->getUnderlyingType().getCanonicalType();
        if (pointer.hasQualifiers() || !pointer->isPointerType())
        {
            return std::nullopt;
        }
        const auto functionType = pointer->getPointeeType();
        const auto* prototype = functionType->getAs<clang::FunctionProtoType>();
        if (!prototype || prototype->isVariadic() || prototype->hasExtParameterInfos() ||
            (prototype->getCallConv() != clang::CC_X86RegCall && prototype->getCallConv() != clang::CC_X86_64SysV &&
             prototype->getCallConv() != clang::CC_PreserveNone))
        {
            return std::nullopt;
        }
        const auto resultType = prototype->getReturnType();
        if (resultType.isNull() || (!resultType->isVoidType() && resultType->isIncompleteType()))
        {
            return std::nullopt;
        }
        for (const auto type : prototype->param_types())
        {
            if (type.isNull() || type->isIncompleteType())
            {
                return std::nullopt;
            }
        }
        auto* declaration = clang::FunctionDecl::Create(
            context, context.getTranslationUnitDecl(), {}, {}, &context.Idents.get("__nsc_cpp_pointer_abi_probe"),
            functionType, context.getTrivialTypeSourceInfo(functionType), clang::SC_Extern);
        if (!declaration)
        {
            return std::nullopt;
        }
        std::vector<clang::ParmVarDecl*> parameters;
        parameters.reserve(prototype->getNumParams());
        for (const auto type : prototype->param_types())
        {
            parameters.push_back(clang::ParmVarDecl::Create(context, declaration, {}, {}, nullptr, type,
                                                            context.getTrivialTypeSourceInfo(type), clang::SC_None,
                                                            nullptr));
        }
        declaration->setParams(parameters);
        llvm::LLVMContext llvmContext;
        auto generator = clang::CreateLLVMCodeGen(ast_->getDiagnostics(), "nsc.cpp.pointer.abi.plan",
                                                  ast_->getVirtualFileSystemPtr(), ast_->getHeaderSearchOpts(),
                                                  ast_->getPreprocessorOpts(), ast_->getCodeGenOpts(), llvmContext);
        if (!generator)
        {
            return std::nullopt;
        }
        generator->Initialize(context);
        std::string error;
        auto plan = abi_plan::copyPlan(*generator, *declaration, error);
        if (!plan || !plan->targetTriple.starts_with("x86_64-pc-windows-msvc"))
        {
            return std::nullopt;
        }
        // This identity denotes an ABI probe, never a linkable C++ symbol.
        plan->symbol = prototype->getCallConv() == clang::CC_X86RegCall ? "__regcall3____nsc_pointer_abi_probe"
                                                                        : "__nsc_pointer_abi_probe";
        return plan;
    }

    std::optional<abi_plan::VariadicCallPlan>
    cVariadicCallAbiPlan(std::string_view name, std::string_view canonicalType,
                         const std::vector<CppType>& optionalArguments) const override
    {
        std::lock_guard lock(mutex_);
        if (!ast_ || name.empty() || canonicalType.empty())
        {
            return std::nullopt;
        }
        auto& context = ast_->getASTContext();
        const clang::FunctionDecl* match = nullptr;
        bool ambiguous = false;
        std::function<void(const clang::DeclContext&)> visit = [&](const clang::DeclContext& scope)
        {
            for (const auto* declaration : scope.decls())
            {
                if (const auto* nested = llvm::dyn_cast<clang::NamespaceDecl>(declaration))
                {
                    visit(*nested);
                    continue;
                }
                if (const auto* linkage = llvm::dyn_cast<clang::LinkageSpecDecl>(declaration))
                {
                    visit(*linkage);
                    continue;
                }
                const auto* candidate = llvm::dyn_cast<clang::FunctionDecl>(declaration);
                if (!candidate || candidate->isImplicit() || !candidate->isExternallyVisible() ||
                    candidate->getNameAsString() != name || candidate->isDependentContext())
                {
                    continue;
                }
                candidate = candidate->getMostRecentDecl();
                if (candidate->getType().getCanonicalType().getAsString() != canonicalType)
                {
                    continue;
                }
                if (match && match->getCanonicalDecl() != candidate->getCanonicalDecl())
                {
                    ambiguous = true;
                }
                else
                {
                    match = candidate;
                }
            }
        };
        visit(*context.getTranslationUnitDecl());
        if (!match || ambiguous)
        {
            return std::nullopt;
        }
        return copyVariadicPlanForDeclaration(match, optionalArguments);
    }

    std::optional<abi_plan::VariadicCallPlan>
    cVariadicFunctionPointerCallAbiPlan(std::string_view name, std::string_view canonicalType,
                                        const std::vector<CppType>& optionalArguments) const override
    {
        std::lock_guard lock(mutex_);
        if (!ast_ || name.empty() || canonicalType.empty())
        {
            return std::nullopt;
        }
        auto& context = ast_->getASTContext();
        const clang::TypedefNameDecl* match = nullptr;
        bool ambiguous = false;
        std::function<void(const clang::DeclContext&)> visit = [&](const clang::DeclContext& scope)
        {
            for (const auto* declaration : scope.decls())
            {
                if (const auto* ns = llvm::dyn_cast<clang::NamespaceDecl>(declaration))
                {
                    if (!ns->isAnonymousNamespace())
                    {
                        visit(*ns);
                    }
                    continue;
                }
                if (const auto* linkage = llvm::dyn_cast<clang::LinkageSpecDecl>(declaration))
                {
                    visit(*linkage);
                    continue;
                }
                const auto* candidate = llvm::dyn_cast<clang::TypedefNameDecl>(declaration);
                if (!candidate || candidate->isImplicit() || candidate->hasAttrs() ||
                    candidate->getQualifiedNameAsString() != name ||
                    candidate->getUnderlyingType().getCanonicalType().getAsString() != canonicalType)
                {
                    continue;
                }
                if (match && match->getCanonicalDecl() != candidate->getCanonicalDecl())
                {
                    ambiguous = true;
                }
                else
                {
                    match = candidate;
                }
            }
        };
        visit(*context.getTranslationUnitDecl());
        if (!match || ambiguous)
        {
            return std::nullopt;
        }
        const auto pointer = match->getUnderlyingType().getCanonicalType();
        if (pointer.hasQualifiers() || !pointer->isPointerType())
        {
            return std::nullopt;
        }
        const auto functionType = pointer->getPointeeType();
        const auto* prototype = functionType->getAs<clang::FunctionProtoType>();
        if (!prototype || !prototype->isVariadic() || prototype->hasExtParameterInfos() ||
            prototype->getCallConv() != clang::CC_X86_64SysV)
        {
            return std::nullopt;
        }
        const auto resultType = prototype->getReturnType();
        if (resultType.isNull() || (!resultType->isVoidType() && resultType->isIncompleteType()))
        {
            return std::nullopt;
        }
        for (const auto type : prototype->param_types())
        {
            if (type.isNull() || type->isIncompleteType())
            {
                return std::nullopt;
            }
        }
        auto* declaration = clang::FunctionDecl::Create(
            context, context.getTranslationUnitDecl(), {}, {}, &context.Idents.get("__nsc_variadic_pointer_abi_probe"),
            functionType, context.getTrivialTypeSourceInfo(functionType), clang::SC_Extern);
        if (!declaration)
        {
            return std::nullopt;
        }
        std::vector<clang::ParmVarDecl*> parameters;
        parameters.reserve(prototype->getNumParams());
        for (const auto type : prototype->param_types())
        {
            parameters.push_back(clang::ParmVarDecl::Create(context, declaration, {}, {}, nullptr, type,
                                                            context.getTrivialTypeSourceInfo(type), clang::SC_None,
                                                            nullptr));
        }
        declaration->setParams(parameters);
        auto plan = copyVariadicPlanForDeclaration(declaration, optionalArguments);
        // The declaration is synthetic and the call is indirect: retain a stable probe identity.
        if (plan && context.getLangOpts().CPlusPlus)
        {
            plan->symbol = "__nsc_variadic_pointer_abi_probe";
        }
        return plan;
    }

    // Caller holds mutex_ and owns the declaration for the duration of this observation.
    std::optional<abi_plan::VariadicCallPlan>
    copyVariadicPlanForDeclaration(const clang::FunctionDecl* match,
                                   const std::vector<CppType>& optionalArguments) const
    {
        if (!ast_ || !match)
        {
            return std::nullopt;
        }
        auto& context = ast_->getASTContext();
        const auto* prototype = match->getType()->getAs<clang::FunctionProtoType>();
        if (!prototype || !prototype->isVariadic())
        {
            return std::nullopt;
        }
        std::function<std::optional<clang::QualType>(const CppType&, unsigned)> resolve =
            [&](const CppType& input, unsigned depth) -> std::optional<clang::QualType>
        {
            if (depth > 16 || input.isConst || input.isVolatile || input.isRestrict || input.canonicalSpelling.empty())
            {
                return std::nullopt;
            }
            clang::QualType result;
            if (input.kind == CppTypeKind::Record)
            {
                if (!input.recordIdentity || input.recordIdentity->name.empty() || !input.recordIdentity->clangUsr ||
                    input.recordIdentity->anonymousContext || input.recordIdentity->specializationContext ||
                    !input.recordIdentity->containingRecords.empty())
                {
                    return std::nullopt;
                }
                std::string qualified;
                for (const auto& segment : input.recordIdentity->namespaceSegments)
                {
                    if (segment.empty())
                    {
                        return std::nullopt;
                    }
                    qualified += segment + "::";
                }
                qualified += input.recordIdentity->name;
                const auto& candidates = findComparableRecordsLocked(qualified);
                if (candidates.size() != 1 || declarationUsr(candidates[0]) != input.recordIdentity->clangUsr)
                {
                    return std::nullopt;
                }
                if (const auto* cpp = llvm::dyn_cast<clang::CXXRecordDecl>(candidates[0]))
                {
                    if (!cpp->isCompleteDefinition() || !cpp->isTriviallyCopyable() || !cpp->isStandardLayout() ||
                        !cpp->hasTrivialDestructor())
                    {
                        return std::nullopt;
                    }
                }
                result = context.getTypeDeclType(static_cast<const clang::TypeDecl*>(candidates[0]));
            }
            else if (input.kind == CppTypeKind::Enumeration)
            {
                if (!input.enumIdentity || input.enumIdentity->anonymousContext || !input.enumIdentity->clangUsr ||
                    input.enumIdentity->qualifiedName.empty())
                {
                    return std::nullopt;
                }
                const clang::EnumDecl* found = nullptr;
                bool ambiguous = false;
                std::function<void(const clang::DeclContext&)> visit = [&](const clang::DeclContext& scope)
                {
                    for (const auto* item : scope.decls())
                    {
                        if (const auto* ns = llvm::dyn_cast<clang::NamespaceDecl>(item))
                        {
                            if (!ns->isAnonymousNamespace())
                            {
                                visit(*ns);
                            }
                            continue;
                        }
                        if (const auto* linkage = llvm::dyn_cast<clang::LinkageSpecDecl>(item))
                        {
                            visit(*linkage);
                            continue;
                        }
                        const auto* candidate = llvm::dyn_cast<clang::EnumDecl>(item);
                        if (!candidate || !candidate->isCompleteDefinition() || !candidate->isScoped() ||
                            candidate->getQualifiedNameAsString() != input.enumIdentity->qualifiedName ||
                            declarationUsr(candidate) != input.enumIdentity->clangUsr)
                        {
                            continue;
                        }
                        if (found && found->getCanonicalDecl() != candidate->getCanonicalDecl())
                        {
                            ambiguous = true;
                        }
                        else
                        {
                            found = candidate;
                        }
                    }
                };
                visit(*context.getTranslationUnitDecl());
                if (!found || ambiguous || !input.enumUnderlying || found->getIntegerType().isNull() ||
                    describeType(found->getIntegerType(), context).canonicalSpelling !=
                        input.enumUnderlying->canonicalSpelling)
                {
                    return std::nullopt;
                }
                result = context.getTypeDeclType(static_cast<const clang::TypeDecl*>(found));
            }
            else if (input.kind == CppTypeKind::Pointer)
            {
                if (!input.element)
                {
                    return std::nullopt;
                }
                auto element = resolve(*input.element, depth + 1);
                if (!element)
                {
                    return std::nullopt;
                }
                result = context.getPointerType(*element);
            }
            else
            {
                const clang::QualType builtins[] = {context.VoidTy,
                                                    context.BoolTy,
                                                    context.CharTy,
                                                    context.SignedCharTy,
                                                    context.UnsignedCharTy,
                                                    context.ShortTy,
                                                    context.UnsignedShortTy,
                                                    context.IntTy,
                                                    context.UnsignedIntTy,
                                                    context.LongTy,
                                                    context.UnsignedLongTy,
                                                    context.LongLongTy,
                                                    context.UnsignedLongLongTy,
                                                    context.FloatTy,
                                                    context.DoubleTy};
                for (const auto type : builtins)
                {
                    if (type.getCanonicalType().getAsString() == input.canonicalSpelling)
                    {
                        result = type;
                        break;
                    }
                }
            }
            if (result.isNull() || result.getCanonicalType().getAsString() != input.canonicalSpelling)
            {
                return std::nullopt;
            }
            if (!((input.kind == CppTypeKind::Void && result->isVoidType()) ||
                  (input.kind == CppTypeKind::Boolean && result->isBooleanType()) ||
                  (input.kind == CppTypeKind::SignedInteger && result->isSignedIntegerType()) ||
                  (input.kind == CppTypeKind::UnsignedInteger && result->isUnsignedIntegerType() &&
                   !result->isBooleanType()) ||
                  (input.kind == CppTypeKind::Floating && result->isRealFloatingType()) ||
                  (input.kind == CppTypeKind::Pointer && result->isPointerType()) ||
                  (input.kind == CppTypeKind::Record && result->isRecordType()) ||
                  (input.kind == CppTypeKind::Enumeration && result->isEnumeralType())))
            {
                return std::nullopt;
            }
            if (!result->isVoidType() &&
                (!input.sizeBits || !input.alignmentBits || *input.sizeBits != context.getTypeSize(result) ||
                 *input.alignmentBits != context.getTypeAlign(result)))
            {
                return std::nullopt;
            }
            return result;
        };
        std::vector<clang::QualType> arguments;
        for (const auto* parameter : match->parameters())
        {
            arguments.push_back(parameter->getType());
        }
        for (const auto& argument : optionalArguments)
        {
            auto resolved = resolve(argument, 0);
            if (!resolved)
            {
                return std::nullopt;
            }
            arguments.push_back(*resolved);
        }
        llvm::LLVMContext llvmContext;
        auto generator = clang::CreateLLVMCodeGen(ast_->getDiagnostics(), "nsc.c.variadic.call.abi",
                                                  ast_->getVirtualFileSystemPtr(), ast_->getHeaderSearchOpts(),
                                                  ast_->getPreprocessorOpts(), ast_->getCodeGenOpts(), llvmContext);
        if (!generator)
        {
            return std::nullopt;
        }
        generator->Initialize(context);
        std::string error;
        return abi_plan::copyVariadicCallPlan(*generator, *match, arguments, error);
    }

    std::optional<std::vector<CppRecordDeclaration>> recordsSnapshot() const override
    {
        auto shared = recordsSnapshotShared();
        if (!shared)
        {
            return std::nullopt;
        }
        return *shared;
    }

    std::shared_ptr<const std::vector<CppRecordDeclaration>> recordsSnapshotShared() const override
    {
        std::lock_guard lock(mutex_);
        if (state_ == CppSessionState::Closed)
        {
            return nullptr;
        }
        if (cache_.records)
        {
            return cache_.records;
        }
        if (!ast_)
        {
            return nullptr;
        }
        // T19-003: a macro expansion session reports only its macros. / Solo sus macros.
        if (options_.macroExpansionOnly)
        {
            cache_.records = std::make_shared<const std::vector<CppRecordDeclaration>>();
            return cache_.records;
        }
        clang::ASTContext& context = ast_->getASTContext();
        std::unique_ptr<clang::MangleContext> mangler(createSessionMangleContext(context));
        std::vector<CppRecordDeclaration> result;
        std::set<const clang::TagDecl*> seen;
        std::vector<const clang::RecordDecl*> observed;
        if (ast_->hasSema() && completeMemberSignatureRecords(context, postParseSema())) // X2
        {
            invalidateAstCachesLocked(false);
        }
        collectRecords(*context.getTranslationUnitDecl(), context, *mangler, seen, result, cache_.fileBufferHashes,
                       ast_->hasSema() ? &postParseSema() : nullptr, &observed, &deducedConstructorUsrs_);
        // EN: T12-001. A trivially copyable C++ record that the C rules may not describe (a base, a declared
        //     constructor, a non-public field, not an aggregate) is returned by value as Clang's code generator
        //     classifies a free function returning it: on the Microsoft ABI such a record goes through memory.
        // ES: T12-001. Un record C++ trivialmente copiable que las reglas de C quiza no describen (una base, un
        //     constructor declarado, un campo no publico, no agregado) se devuelve por valor como clasifica el
        //     generador de codigo de Clang una funcion libre que lo devuelve: en el ABI de Microsoft va en memoria.
        if (context.getLangOpts().CPlusPlus && observed.size() == result.size())
        {
            llvm::LLVMContext llvmContext;
            std::unique_ptr<clang::CodeGenerator> generator;
            for (std::size_t index = 0; index < result.size(); ++index)
            {
                auto& value = result[index];
                const auto* record = llvm::dyn_cast<clang::CXXRecordDecl>(observed[index]);
                if (!value.isCxx || !value.complete || !value.valueTraits || !value.valueTraits->triviallyCopyable ||
                    !record || !record->isCompleteDefinition() || record->isDependentContext() ||
                    (record->getNumBases() == 0 && !record->hasUserDeclaredConstructor() &&
                     !record->hasPrivateFields() && !record->hasProtectedFields() && record->isAggregate()))
                {
                    continue;
                }
                if (!generator)
                {
                    generator = clang::CreateLLVMCodeGen(
                        ast_->getDiagnostics(), "nsc.cpp.record.return.abi", ast_->getVirtualFileSystemPtr(),
                        ast_->getHeaderSearchOpts(), ast_->getPreprocessorOpts(), ast_->getCodeGenOpts(), llvmContext);
                    if (!generator)
                    {
                        break;
                    }
                    generator->Initialize(context);
                }
                const clang::QualType recordType = context.getCanonicalTagType(record);
                const auto functionType = context.getCanonicalType(
                    context.getFunctionType(recordType, {}, clang::FunctionProtoType::ExtProtoInfo()));
                const auto prototype = functionType.getAs<clang::FunctionProtoType>();
                if (!prototype)
                {
                    continue;
                }
                const auto& arranged = clang::CodeGen::arrangeFreeFunctionType(generator->CGM(), prototype);
                value.indirectReturn = arranged.getReturnInfo().isIndirect();
            }
        }
        cache_.records = std::make_shared<const std::vector<CppRecordDeclaration>>(std::move(result));
        return cache_.records;
    }

    std::optional<bool> cRecordHasPlainReplaySyntax(std::string_view name) const override
    {
        std::lock_guard lock(mutex_);
        if (!ast_ || name.empty() || ast_->getASTContext().getLangOpts().CPlusPlus)
        {
            return std::nullopt;
        }
        const auto& records = findComparableRecordsLocked(name);
        if (records.size() != 1)
        {
            return std::nullopt;
        }
        const auto* record = records.front();
        // EN: T09-003. Alignment attributes (_Alignas, alignas, aligned, __declspec(align)) only raise the
        //     alignment the layout already shows; the replay rebuilds them from the offsets and the record
        //     alignment. Any other attribute, and alignment on a record with bitfields, keeps it out.
        // ES: T09-003. Los atributos de alineacion (_Alignas, alignas, aligned, __declspec(align)) solo elevan la
        //     alineacion que el layout ya muestra; el replay los reconstruye a partir de los desplazamientos y de
        //     la alineacion del record. Cualquier otro atributo, o alineacion con campos de bits, lo deja fuera.
        // EN: T19-030. Also `#pragma pack` (MaxFieldAlignmentAttr), which the replay infers from the offsets, and
        //     attributes that change neither the layout nor the passing of the record (deprecated, unavailable,
        //     unused, annotate). The caller compares the whole replayed layout with the catalogue.
        // ES: T19-030. Tambien `#pragma pack` (MaxFieldAlignmentAttr), que el replay infiere de los desplazamientos,
        //     y atributos que no cambian el layout ni el paso del record (deprecated, unavailable, unused,
        //     annotate). Quien llama compara todo el layout reproducido con el catalogo.
        const auto onlyAlignment = [](const clang::Decl& declaration)
        {
            return std::all_of(
                declaration.attr_begin(), declaration.attr_end(),
                [&](const clang::Attr* attribute)
                {
                    if (const auto* aligned = llvm::dyn_cast<clang::AlignedAttr>(attribute))
                    {
                        return !aligned->isAlignmentDependent();
                    }
                    // EN: Also may_alias, visibility, randomize_layout (no effect without a seed; the layout is
                    //     compared anyway), ms_struct (the default layout of this target), transparent_union (on
                    //     this target it changes neither layout nor register class) and packed on a field, which
                    //     the replay writes back.
                    // ES: Tambien may_alias, visibility, randomize_layout (sin efecto sin semilla; el layout se
                    //     compara igual), ms_struct (el layout por defecto de este destino), transparent_union (en
                    //     este destino no cambia el layout ni la clase de registro) y packed en un campo, que el
                    //     replay reescribe.
                    return llvm::isa<clang::DeprecatedAttr>(attribute) ||
                           llvm::isa<clang::UnavailableAttr>(attribute) || llvm::isa<clang::UnusedAttr>(attribute) ||
                           llvm::isa<clang::AnnotateAttr>(attribute) || llvm::isa<clang::MayAliasAttr>(attribute) ||
                           llvm::isa<clang::VisibilityAttr>(attribute) ||
                           llvm::isa<clang::TypeVisibilityAttr>(attribute) ||
                           llvm::isa<clang::RandomizeLayoutAttr>(attribute) ||
                           (llvm::isa<clang::RecordDecl>(declaration) &&
                            (llvm::isa<clang::MaxFieldAlignmentAttr>(attribute) ||
                             llvm::isa<clang::MSStructAttr>(attribute) ||
                             llvm::isa<clang::TransparentUnionAttr>(attribute))) ||
                           (llvm::isa<clang::FieldDecl>(declaration) && llvm::isa<clang::PackedAttr>(attribute));
                });
        };
        if (!onlyAlignment(*record) || record->field_empty())
        {
            return false;
        }
        for (const auto* field : record->fields())
        {
            const auto type = field->getType();
            if (type.isNull() || !onlyAlignment(*field) || field->isAnonymousStructOrUnion() ||
                (field->isBitField() &&
                 ((field->getIdentifier() && field->getBitWidthValue() == 0) || !type->isIntegerType())) ||
                !hasReplayBuiltinOrArray(type))
            {
                return false;
            }
        }
        // EN: T19-030. Alignment on a record with bit-fields enters too: the replay infers it and the caller
        //     compares the replayed layout.
        // ES: T19-030. La alineacion en un record con bit-fields tambien entra: el replay la infiere y quien llama
        //     compara el layout reproducido.
        return true;
    }

    std::optional<bool> cppRecordHasPlainReplaySyntax(std::string_view name) const override
    {
        std::lock_guard lock(mutex_);
        if (!ast_ || name.empty() || !ast_->getASTContext().getLangOpts().CPlusPlus)
        {
            return std::nullopt;
        }
        const auto& records = findComparableRecordsLocked(name);
        if (records.size() != 1)
        {
            return std::nullopt;
        }
        const auto* record = llvm::dyn_cast<clang::CXXRecordDecl>(records.front());
        if (!record || !record->isCompleteDefinition() || !record->isStruct() || record->hasAttrs() ||
            !record->isTriviallyCopyable() || !record->isStandardLayout() || !record->hasTrivialDestructor() ||
            record->getNumBases() != 0 || record->field_empty())
        {
            return false;
        }
        for (const auto* parent = record->getDeclContext(); !parent->isTranslationUnit(); parent = parent->getParent())
        {
            const auto* ns = llvm::dyn_cast<clang::NamespaceDecl>(parent);
            if (!ns || ns->isAnonymousNamespace() || !ns->getIdentifier())
            {
                return false;
            }
        }
        for (const auto* field : record->fields())
        {
            const auto type = field->getType();
            if (type.isNull() || type.hasQualifiers() || field->hasAttrs() || field->isAnonymousStructOrUnion() ||
                field->isBitField())
            {
                return false;
            }
            const auto* array = llvm::dyn_cast<clang::ConstantArrayType>(type.getTypePtr());
            if (!type->isBuiltinType() &&
                (!array || !array->getElementType()->isBuiltinType() || !hasReplayBuiltinOrArray(type)))
            {
                return false;
            }
        }
        return true;
    }

    std::optional<bool> cRecordHasPackedReplaySyntax(std::string_view name) const override
    {
        std::lock_guard lock(mutex_);
        if (!ast_ || name.empty() || ast_->getASTContext().getLangOpts().CPlusPlus)
        {
            return std::nullopt;
        }
        const auto& records = findComparableRecordsLocked(name);
        if (records.size() != 1)
        {
            return std::nullopt;
        }
        const auto* record = records.front();
        if (!record->hasAttr<clang::PackedAttr>() || record->field_empty())
        {
            return false;
        }
        for (const auto* attribute : record->attrs())
        {
            if (!llvm::isa<clang::PackedAttr>(attribute))
            {
                return false;
            }
        }
        for (const auto* field : record->fields())
        {
            const auto type = field->getType();
            if (type.isNull() || field->hasAttrs() || field->isAnonymousStructOrUnion() ||
                (field->isBitField() &&
                 ((field->getIdentifier() && field->getBitWidthValue() == 0) || !type->isIntegerType())) ||
                !hasReplayBuiltinOrArray(type))
            {
                return false;
            }
        }
        return true;
    }

    std::optional<std::vector<CppTypeAliasDeclaration>> typeAliasesSnapshot() const override
    {
        auto shared = typeAliasesSnapshotShared();
        if (!shared)
        {
            return std::nullopt;
        }
        return *shared;
    }

    std::shared_ptr<const std::vector<CppTypeAliasDeclaration>> typeAliasesSnapshotShared() const override
    {
        std::lock_guard lock(mutex_);
        if (state_ == CppSessionState::Closed)
        {
            return nullptr;
        }
        if (cache_.typeAliases)
        {
            return cache_.typeAliases;
        }
        if (!ast_)
        {
            return nullptr;
        }
        // T19-003: a macro expansion session reports only its macros. / Solo sus macros.
        if (options_.macroExpansionOnly)
        {
            cache_.typeAliases = std::make_shared<const std::vector<CppTypeAliasDeclaration>>();
            return cache_.typeAliases;
        }
        auto& context = ast_->getASTContext();
        std::vector<CppTypeAliasDeclaration> result;
        std::set<const clang::TypedefNameDecl*> seen;
        collectTypeAliases(*context.getTranslationUnitDecl(), context, seen, result);
        addInlineNamespaceTypeNames(context, result);
        // NM2: the object-like macros whose one token names a top-level namespace. / Las macros de objeto cuyo unico
        //     token nombra un namespace de nivel superior.
        const auto macroNamespaces = macroNamespaceAliases(ast_->getPreprocessor(), context);
        addNamespaceAliasTypeNames(context, result, macroNamespaces);
        addMacroTypeAliases(ast_->getPreprocessor(), context, result); // L-085
        addInheritedNestedTypeNames(context, result);                  // IN2
        addRecordNestedTypeAliases(context, result);                   // N-3
        // T19-003: a C macro that names a type is an alias with its name. / Una macro C que nombra un tipo es un alias
        //     con su nombre.
        for (auto& value : result)
        {
            if (const auto found = macroOfType_.find(value.name); found != macroOfType_.end())
            {
                value.name = found->second;
                value.qualifiedName = found->second;
            }
        }
        cache_.typeAliases = std::make_shared<const std::vector<CppTypeAliasDeclaration>>(std::move(result));
        return cache_.typeAliases;
    }

    std::optional<std::vector<CppEnumDeclaration>> enumsSnapshot() const override
    {
        auto shared = enumsSnapshotShared();
        if (!shared)
        {
            return std::nullopt;
        }
        return *shared;
    }

    std::shared_ptr<const std::vector<CppEnumDeclaration>> enumsSnapshotShared() const override
    {
        std::lock_guard lock(mutex_);
        if (state_ == CppSessionState::Closed)
        {
            return nullptr;
        }
        if (cache_.enums)
        {
            return cache_.enums;
        }
        if (!ast_)
        {
            return nullptr;
        }
        // T19-003: a macro expansion session reports only its macros. / Solo sus macros.
        if (options_.macroExpansionOnly)
        {
            cache_.enums = std::make_shared<const std::vector<CppEnumDeclaration>>();
            return cache_.enums;
        }
        auto& context = ast_->getASTContext();
        std::vector<CppEnumDeclaration> result;
        std::set<const clang::EnumDecl*> seen;
        collectEnums(*context.getTranslationUnitDecl(), context, seen, result, cache_.fileBufferHashes);
        if (const auto* input = std::get_if<CppBufferInput>(&options_.input))
        {
            auto path = input->virtualPath;
            if (path.is_relative())
            {
                path = options_.workingDirectory / path;
            }
            path = path.lexically_normal();
            auto contents = std::make_shared<const std::string>(input->contents);
            for (auto& item : result)
            {
                if (item.sourceProvenance && item.sourceProvenance->sourcePath.lexically_normal() == path)
                {
                    item.transientSourceBuffer = contents;
                }
            }
        }
        cache_.enums = std::make_shared<const std::vector<CppEnumDeclaration>>(std::move(result));
        return cache_.enums;
    }

    std::optional<std::vector<CppImplicitLifetimeDeclaration>>
    implicitLifetimeDeclarations(std::string_view name) const override
    {
        std::lock_guard lock(mutex_);
        if (!ast_ || !ast_->hasSema() || name.empty() || !ast_->getASTContext().getLangOpts().CPlusPlus)
        {
            return std::nullopt;
        }
        auto& context = ast_->getASTContext();
        const auto& records = findComparableRecordsLocked(name);
        if (records.size() != 1)
        {
            return std::nullopt;
        }
        auto* record = llvm::dyn_cast<clang::CXXRecordDecl>(const_cast<clang::RecordDecl*>(records.front()));
        if (!record || !record->isCompleteDefinition() || record->isDependentContext())
        {
            return std::nullopt;
        }
        postParseSema().ForceDeclarationOfImplicitMembers(record);
        std::vector<CppImplicitLifetimeDeclaration> result;
        std::unique_ptr<clang::MangleContext> mangler(createSessionMangleContext(context));
        for (const auto* method : record->methods())
        {
            if (!method->isImplicit())
            {
                continue;
            }
            std::optional<CppImplicitLifetimeKind> kind;
            if (const auto* ctor = llvm::dyn_cast<clang::CXXConstructorDecl>(method))
            {
                if (ctor->isDefaultConstructor())
                {
                    kind = CppImplicitLifetimeKind::DefaultConstructor;
                }
                else if (ctor->isCopyConstructor())
                {
                    kind = CppImplicitLifetimeKind::CopyConstructor;
                }
                else if (ctor->isMoveConstructor())
                {
                    kind = CppImplicitLifetimeKind::MoveConstructor;
                }
            }
            else if (llvm::isa<clang::CXXDestructorDecl>(method))
            {
                kind = CppImplicitLifetimeKind::Destructor;
            }
            if (!kind)
            {
                continue;
            }
            CppExceptionSpecification specification = CppExceptionSpecification::Unresolved;
            if (const auto* prototype = method->getType()->getAs<clang::FunctionProtoType>())
            {
                if (!method->isDeleted() && prototype->getExceptionSpecType() == clang::EST_Unevaluated)
                {
                    prototype = postParseSema().ResolveExceptionSpec(method->getLocation(), prototype);
                }
                if (prototype)
                {
                    if (!clang::isUnresolvedExceptionSpec(prototype->getExceptionSpecType()))
                    {
                        specification = prototype->isNothrow() ? CppExceptionSpecification::NonThrowing
                                                               : CppExceptionSpecification::PotentiallyThrowing;
                    }
                }
            }
            CppImplicitLifetimeDeclaration item{*kind,
                                                method->getType().getCanonicalType().getAsString(),
                                                {},
                                                describeAccess(method->getAccess()),
                                                method->isDeleted(),
                                                method->isTrivial(),
                                                specification,
                                                std::nullopt,
                                                method->hasAttr<clang::DLLImportAttr>()};
            if (method->isExternallyVisible() && !method->isDeleted())
            {
                llvm::SmallString<128> symbol;
                llvm::raw_svector_ostream stream(symbol);
                if (const auto* ctor = llvm::dyn_cast<clang::CXXConstructorDecl>(method))
                {
                    mangler->mangleName(clang::GlobalDecl(ctor, clang::Ctor_Complete), stream);
                }
                else if (const auto* dtor = llvm::dyn_cast<clang::CXXDestructorDecl>(method))
                {
                    const auto variant =
                        context.getTargetInfo().getCXXABI().isMicrosoft() && dtor->getParent()->getNumVBases() == 0
                            ? clang::Dtor_Base
                            : clang::Dtor_Complete;
                    mangler->mangleName(clang::GlobalDecl(dtor, variant), stream);
                }
                item.abiSymbol = std::string(symbol.str());
            }
            for (const auto* parameter : method->parameters())
            {
                CppFunctionParameter captured{parameter->getNameAsString(), parameter->getType().getAsString(),
                                              parameter->getType().getCanonicalType().getAsString(),
                                              describeType(parameter->getType(), context), parameter->hasDefaultArg()};
                captureDefaultArgument(*parameter, context, captured);
                if (const auto* size = parameter->getAttr<clang::PassObjectSizeAttr>())
                {
                    captured.objectSizeMode = static_cast<std::uint8_t>(size->getType());
                    captured.objectSizeDynamic = size->isDynamic();
                }
                item.parameters.push_back(std::move(captured));
            }
            result.push_back(std::move(item));
        }
        return result;
    }

    std::optional<CppRecordValueOperations> recordValueOperations(std::string_view name) const override
    {
        std::lock_guard lock(mutex_);
        if (!ast_ || !ast_->hasSema() || name.empty() || !ast_->getASTContext().getLangOpts().CPlusPlus)
        {
            return std::nullopt;
        }
        const auto& records = findComparableRecordsLocked(name);
        if (records.size() != 1)
        {
            return std::nullopt;
        }
        auto* record = llvm::dyn_cast<clang::CXXRecordDecl>(const_cast<clang::RecordDecl*>(records.front()));
        if (!record || !record->isCompleteDefinition() || record->isDependentContext())
        {
            return std::nullopt;
        }
        auto& sema = postParseSema();
        sema.ForceDeclarationOfImplicitMembers(record);
        const auto select = [&](clang::CXXSpecialMemberKind kind, bool constArgument)
        {
            const auto result = sema.LookupSpecialMember(record, kind, constArgument, false, false, false, false);
            CppSpecialMemberSelection selected;
            using Status = clang::Sema::SpecialMemberOverloadResult;
            if (result.getKind() == Status::Success)
            {
                selected.status = CppSpecialMemberSelectionStatus::Selected;
            }
            else if (result.getKind() == Status::Ambiguous)
            {
                selected.status = CppSpecialMemberSelectionStatus::Ambiguous;
            }
            if (const auto* method = result.getMethod())
            {
                selected.access = describeAccess(method->getAccess());
                selected.isDeleted = method->isDeleted();
                selected.isTrivial = method->isTrivial();
            }
            return selected;
        };
        CppRecordValueOperations operations{select(clang::CXXSpecialMemberKind::CopyConstructor, true),
                                            select(clang::CXXSpecialMemberKind::CopyConstructor, false),
                                            select(clang::CXXSpecialMemberKind::Destructor, false),
                                            select(clang::CXXSpecialMemberKind::DefaultConstructor, false),
                                            select(clang::CXXSpecialMemberKind::CopyAssignment, true),
                                            select(clang::CXXSpecialMemberKind::CopyAssignment, false),
                                            declarationUsr(record)};
        operations.constructFromRvalue = select(clang::CXXSpecialMemberKind::MoveConstructor, false);
        return operations;
    }

    // AB0 S5 (T075): the implicit member emitImplicitLifetimeIR emits for (name, requested), defined in the AST,
    // or null. Extracted unchanged from emitImplicitLifetimeIR so the batch form selects exactly the same member.
    clang::CXXMethodDecl* selectImplicitLifetimeMemberLocked(std::string_view name,
                                                             CppImplicitLifetimeKind requested) const
    {
        if (!ast_ || !ast_->hasSema() || name.empty() || !ast_->getASTContext().getLangOpts().CPlusPlus ||
            (requested != CppImplicitLifetimeKind::DefaultConstructor &&
             requested != CppImplicitLifetimeKind::Destructor))
        {
            return nullptr;
        }
        const auto& records = findComparableRecordsLocked(name);
        if (records.size() != 1)
        {
            return nullptr;
        }
        auto* record = llvm::dyn_cast<clang::CXXRecordDecl>(const_cast<clang::RecordDecl*>(records.front()));
        if (!record || !record->isCompleteDefinition() || record->isDependentContext() || record->getNumVBases() != 0)
        {
            return nullptr;
        }
        auto& sema = postParseSema();
        sema.ForceDeclarationOfImplicitMembers(record);
        clang::CXXMethodDecl* selected = nullptr;
        for (auto* method : record->methods())
        {
            if (!method->isImplicit() || method->isDeleted() || method->getAccess() != clang::AS_public)
            {
                continue;
            }
            const auto* ctor = llvm::dyn_cast<clang::CXXConstructorDecl>(method);
            const bool matches = requested == CppImplicitLifetimeKind::DefaultConstructor
                                     ? ctor && ctor->isDefaultConstructor()
                                     : llvm::isa<clang::CXXDestructorDecl>(method);
            if (!matches)
            {
                continue;
            }
            if (selected)
            {
                return nullptr;
            }
            selected = method;
        }
        if (!selected)
        {
            return nullptr;
        }
        if (!selected->doesThisDeclarationHaveABody())
        {
            if (auto* ctor = llvm::dyn_cast<clang::CXXConstructorDecl>(selected))
            {
                sema.DefineImplicitDefaultConstructor(selected->getLocation(), ctor);
            }
            else
            {
                sema.DefineImplicitDestructor(selected->getLocation(), llvm::cast<clang::CXXDestructorDecl>(selected));
            }
            sema.PerformPendingInstantiations();
        }
        if (selected->isInvalidDecl() || !selected->doesThisDeclarationHaveABody())
        {
            return nullptr;
        }
        return selected;
    }

    // AB0 S5 (T075): the symbol emitImplicitLifetimeIR exports for a selected member (complete constructor; base
    // destructor under the Microsoft ABI, complete otherwise), with its address requested from the generator.
    static std::string requestImplicitLifetimeSymbol(clang::CodeGenerator& generator, clang::ASTContext& context,
                                                     clang::CXXMethodDecl* selected)
    {
        if (auto* ctor = llvm::dyn_cast<clang::CXXConstructorDecl>(selected))
        {
            const clang::GlobalDecl declaration(ctor, clang::Ctor_Complete);
            std::string symbol = generator.GetMangledName(declaration).str();
            generator.GetAddrOfGlobal(declaration, false);
            return symbol;
        }
        auto* dtor = llvm::cast<clang::CXXDestructorDecl>(selected);
        const auto variant =
            context.getTargetInfo().getCXXABI().isMicrosoft() ? clang::Dtor_Base : clang::Dtor_Complete;
        const clang::GlobalDecl declaration(dtor, variant);
        std::string symbol = generator.GetMangledName(declaration).str();
        generator.GetAddrOfGlobal(declaration, false);
        return symbol;
    }

    std::optional<std::string>
    emitImplicitLifetimeIRBatch(std::span<const CppImplicitLifetimeIRRequest> requests) const override
    {
        std::lock_guard lock(mutex_);
        if (requests.empty())
        {
            return std::nullopt;
        }
        // AB0 S5 (T075): every member is selected exactly as emitImplicitLifetimeIR selects it; one failure
        // fails the batch (the caller then emits one by one, which names the member that fails).
        std::vector<clang::CXXMethodDecl*> selected;
        std::set<const clang::Decl*> handled;
        for (const auto& request : requests)
        {
            auto* member = selectImplicitLifetimeMemberLocked(request.qualifiedType, request.kind);
            if (!member)
            {
                return std::nullopt;
            }
            if (handled.insert(member).second)
            {
                selected.push_back(member);
            }
        }
        auto& context = ast_->getASTContext();
        llvm::LLVMContext llvmContext;
        // One CodeGenerator, one offer, one HandleTranslationUnit for the whole batch.
        const auto combined = [&]() -> std::unique_ptr<llvm::Module>
        {
            clearEarlierErrorsLocked(); // SE1
            auto generator = clang::CreateLLVMCodeGen(ast_->getDiagnostics(), "nsc.cpp.lifetime",
                                                      ast_->getVirtualFileSystemPtr(), ast_->getHeaderSearchOpts(),
                                                      ast_->getPreprocessorOpts(), ast_->getCodeGenOpts(), llvmContext);
            if (!generator)
            {
                return nullptr;
            }
            generator->Initialize(context);
            for (auto* member : selected)
            {
                if (!generator->HandleTopLevelDecl(clang::DeclGroupRef(member)))
                {
                    return nullptr;
                }
            }
            std::vector<std::string> symbols;
            symbols.reserve(selected.size());
            for (auto* member : selected)
            {
                symbols.push_back(requestImplicitLifetimeSymbol(*generator, context, member));
                if (symbols.back().empty())
                {
                    return nullptr;
                }
            }
            if (!offerVagueLinkageDefinitions(*generator, context, handled, &vagueLinkageIndexLocked()))
            {
                return nullptr;
            }
            generator->HandleTranslationUnit(context);
            std::unique_ptr<llvm::Module> module(generator->ReleaseModule());
            if (!module)
            {
                return nullptr;
            }
            for (const auto& symbol : symbols)
            {
                auto* emitted = module->getFunction(symbol);
                if (!emitted || emitted->isDeclaration())
                {
                    return nullptr;
                }
                // Same treatment as emitImplicitLifetimeIR (linkonce_odr to weak_odr), per symbol.
                if (emitted->hasLinkOnceODRLinkage())
                {
                    emitted->setLinkage(llvm::GlobalValue::WeakODRLinkage);
                }
            }
            return module;
        };
        auto module = combined();
        if (!module)
        {
            // AB0 S5 (T077): the shared generator did not give every member; each member's own module (exactly
            // the one emitImplicitLifetimeIR builds) is linked into one, so the group still yields one object.
            basic::PhaseCounters::add("cpp.lifetime.batch-linked");
            for (auto* member : selected)
            {
                auto single = emitImplicitLifetimeModuleLocked(member, llvmContext);
                if (!single)
                {
                    return std::nullopt;
                }
                if (!module)
                {
                    module = std::move(single);
                }
                else if (llvm::Linker::linkModules(*module, std::move(single)))
                {
                    return std::nullopt;
                }
            }
        }
        if (!module || llvm::verifyModule(*module, &llvm::errs()))
        {
            return std::nullopt;
        }
        std::string ir;
        llvm::raw_string_ostream stream(ir);
        module->print(stream, nullptr);
        return ir;
    }

    std::optional<std::string> emitImplicitLifetimeIR(std::string_view name,
                                                      CppImplicitLifetimeKind requested) const override
    {
        std::lock_guard lock(mutex_);
        auto* selected = selectImplicitLifetimeMemberLocked(name, requested);
        if (!selected)
        {
            return std::nullopt;
        }
        llvm::LLVMContext llvmContext;
        auto module = emitImplicitLifetimeModuleLocked(selected, llvmContext);
        if (!module || llvm::verifyModule(*module, &llvm::errs()))
        {
            return std::nullopt;
        }
        std::string ir;
        llvm::raw_string_ostream stream(ir);
        module->print(stream, nullptr);
        return ir;
    }

    // AB0 S5 (T077): the module emitImplicitLifetimeIR builds for one selected member, before verification and
    // printing; extracted unchanged so the linked form of the batch uses the same module for each member.
    std::unique_ptr<llvm::Module> emitImplicitLifetimeModuleLocked(clang::CXXMethodDecl* selected,
                                                                   llvm::LLVMContext& llvmContext) const
    {
        auto& context = ast_->getASTContext();
        clearEarlierErrorsLocked(); // SE1
        auto generator = clang::CreateLLVMCodeGen(ast_->getDiagnostics(), "nsc.cpp.lifetime",
                                                  ast_->getVirtualFileSystemPtr(), ast_->getHeaderSearchOpts(),
                                                  ast_->getPreprocessorOpts(), ast_->getCodeGenOpts(), llvmContext);
        if (!generator)
        {
            return nullptr;
        }
        generator->Initialize(context);
        if (!generator->HandleTopLevelDecl(clang::DeclGroupRef(selected)))
        {
            return nullptr;
        }
        const std::string requestedSymbol = requestImplicitLifetimeSymbol(*generator, context, selected);
        // Offer vague-linkage inline/template definitions reached by the implicit ctor/dtor body
        // (e.g. MSVC STL helpers like std::_Destroy_in_place, std::_Deallocate, std::exchange).
        if (!offerVagueLinkageDefinitions(*generator, context, selected, &vagueLinkageIndexLocked()))
        {
            return nullptr;
        }
        generator->HandleTranslationUnit(context);
        std::unique_ptr<llvm::Module> module(generator->ReleaseModule());
        if (!module || requestedSymbol.empty())
        {
            return nullptr;
        }
        auto* emitted = module->getFunction(requestedSymbol);
        if (!emitted || emitted->isDeclaration())
        {
            return nullptr;
        }
        // An isolated linkonce_odr definition can be discarded as unused at O2 before
        // another object is linked. Keep COMDAT deduplication while retaining this export.
        if (emitted->hasLinkOnceODRLinkage())
        {
            emitted->setLinkage(llvm::GlobalValue::WeakODRLinkage);
        }
        return module;
    }

    static void serializeModuleToBitcode(const llvm::Module& module, std::vector<std::uint8_t>& out)
    {
        llvm::SmallVector<char, 0> buffer;
        llvm::raw_svector_ostream stream(buffer);
        llvm::WriteBitcodeToFile(module, stream);
        out.assign(reinterpret_cast<const std::uint8_t*>(buffer.data()),
                   reinterpret_cast<const std::uint8_t*>(buffer.data() + buffer.size()));
    }

    bool supportsBitcodeEmission() const noexcept override
    {
        return true;
    }

    std::vector<std::string> emitCppMemberThunkIR(const std::vector<std::string>& symbols,
                                                  std::vector<std::string>& emitted,
                                                  bool allMembers = false) const override
    {
        std::vector<std::string> modules;
        std::string unusedError;
        emitCppMemberThunkImpl(symbols, emitted, allMembers, nullptr, &modules, unusedError, 0);
        return modules;
    }

    bool emitCppMemberThunkBitcodeChunks(const std::vector<std::string>& symbols, std::vector<std::string>& emitted,
                                         bool allMembers, const CppBitcodeChunkCallback& onChunk, std::string& error,
                                         std::size_t maxSymbolsPerChunk = 192) const override
    {
        error.clear();
        return emitCppMemberThunkImpl(symbols, emitted, allMembers, &onChunk, nullptr, error,
                                      std::max<std::size_t>(1, maxSymbolsPerChunk));
    }

    bool emitCppMemberThunkImpl(const std::vector<std::string>& symbols, std::vector<std::string>& emitted,
                                bool allMembers, const CppBitcodeChunkCallback* onBitcodeChunk,
                                std::vector<std::string>* outIrModules, std::string& error,
                                std::size_t maxSymbolsPerChunk) const
    {
        // EN: T12-004. Each requested adapter names a record of this translation unit and a method it
        //     reaches (cppMemberThunkSymbol). Its source is appended to the analyzed source and Clang compiles
        //     the call `self->m(args)` on the derived type, so this adjustment, virtual dispatch and virtual
        //     bases are Clang's. A class result is returned through the pointer after self, which is the
        //     physical ABI of a Microsoft C++ instance method; a reference result as its address.
        // ES: T12-004. Cada adaptador pedido nombra un record de esta unidad de traduccion y un metodo que
        //     alcanza (cppMemberThunkSymbol). Su fuente se anade a la fuente analizada y Clang compila la
        //     llamada `self->m(args)` sobre el tipo derivado, asi que el ajuste de this, el despacho virtual y
        //     las bases virtuales son de Clang. Un resultado de clase se devuelve por el puntero que sigue a
        //     self, que es el ABI fisico de un metodo de instancia C++ de Microsoft; una referencia, por su
        //     direccion.
        emitted.clear();
        std::lock_guard lock(mutex_);
        // L02: a PCH-materialized session has an empty buffer source_ because all declarations come from
        // `-include-pch`; still emit member/constructor thunks by compiling snippets on top of that PCH.
        const bool hasPrecompiledHeader = options_.precompiledHeaderPath && !options_.precompiledHeaderPath->empty();
        if (!ast_ || (source_.empty() && !hasPrecompiledHeader) || !ast_->getASTContext().getLangOpts().CPlusPlus)
        {
            return true;
        }
        traceCppEmission("member adapters of " + inputPath_);
        std::set<std::string> wanted;
        for (const auto& symbol : symbols)
        {
            if (std::string_view(symbol).starts_with(cppMemberThunkPrefix))
            {
                wanted.insert(symbol);
            }
        }
        if (wanted.empty())
        {
            return true;
        }
        auto& context = ast_->getASTContext();

        // T19-006: a default-argument adapter has its number of written arguments, and a free function has no
        // record. / Un adaptador de predeterminados tiene su numero de argumentos; una funcion libre, sin record.
        struct Request
        {
            std::string symbol;
            const clang::CXXRecordDecl* record;
            const clang::CXXMethodDecl* method;
            bool freeOperator = false;
            const clang::FunctionDecl* function = nullptr;
            std::optional<std::size_t> defaultArity{};
            bool byValueReferences = false;
            bool factoryResult = false;
            bool callerStorage = false;
            // X2: the C++20 `!=` rewritten from `==`. / El `!=` reescrito desde `==`.
            bool negated = false;
            // X2: a C++20 relational operator rewritten from `<=>` (`<`, `<=`, `>`, `>=`). / Un
            //     operador relacional reescrito desde `<=>`.
            std::string rewrittenComparison{};
            // HN1: `return new T(args)` / `delete self`. / Los adaptadores de heap.
            bool heapNew = false;
            bool heapDelete = false;
            // CS1: `return &(*self)[i];` through the record's pointer conversion. / A traves de la
            //     conversion a puntero del record.
            bool conversionSubscript = false;
            // X3b: `self->Base::m(args)` non-virtual base call for `base.m(args)`. / Llamada no virtual
            //     a la base para `base.m(args)`.
            bool nonVirtual = false;
            const clang::CXXRecordDecl* dynamicTarget = nullptr;
            bool exceptionDescriptor = false;
            bool throwValue = false;
            bool throwConstValue = false;
        };

        const auto hasByValueRecordParam = [](const clang::FunctionDecl& function)
        {
            for (unsigned index = 0; index < function.getNumParams(); ++index)
            {
                if (cppNonTrivialRecordValue(function.getParamDecl(index)->getType()))
                {
                    return true;
                }
            }
            return false;
        };
        const auto defaultArities = [&](const clang::FunctionDecl& function)
        {
            std::vector<std::size_t> arities;
            for (unsigned index = 0; index < function.getNumParams(); ++index)
            {
                if (function.getParamDecl(index)->hasDefaultArg())
                {
                    arities.push_back(index);
                }
            }
            if (hasByValueRecordParam(function))
            {
                arities.push_back(function.getNumParams());
            }
            return arities;
        };
        std::vector<Request> requests;
        std::set<std::string> found;
        std::unique_ptr<clang::MangleContext> heapMangler(createSessionMangleContext(context)); // HN1
        std::function<void(const clang::DeclContext&)> visit = [&](const clang::DeclContext& scope)
        {
            // X2: the implicit specializations of a class template (an iterator) have adapters too. / Las
            //     especializaciones implicitas de una plantilla de clase tambien tienen adaptadores.
            std::vector<const clang::Decl*> declarations;
            for (const auto* declaration : scope.decls())
            {
                declarations.push_back(declaration);
                if (const auto* classTemplate = llvm::dyn_cast<clang::ClassTemplateDecl>(declaration))
                {
                    for (const auto* specialization : classTemplate->specializations())
                    {
                        declarations.push_back(specialization);
                    }
                }
            }
            for (const auto* declaration : declarations)
            {
                if (const auto* record = llvm::dyn_cast<clang::CXXRecordDecl>(declaration))
                {
                    if (!record->isThisDeclarationADefinition() || !record->isCompleteDefinition() ||
                        record->isDependentContext() ||
                        record->getQualifiedNameAsString().find('(') != std::string::npos)
                    {
                        continue;
                    }
                    if (const auto recordUsr = declarationUsr(record))
                    {
                        const auto descriptor = cppExceptionDescriptorThunkSymbol(*recordUsr);
                        if (wanted.contains(descriptor) && found.insert(descriptor).second)
                        {
                            Request request{descriptor, record, nullptr};
                            request.exceptionDescriptor = true;
                            requests.push_back(std::move(request));
                        }
                        for (const bool isConst : {false, true})
                        {
                            const auto throwValue = cppThrowValueThunkSymbol(*recordUsr, isConst);
                            if (wanted.contains(throwValue) && found.insert(throwValue).second)
                            {
                                Request request{throwValue, record, nullptr};
                                request.throwValue = true;
                                request.throwConstValue = isConst;
                                requests.push_back(std::move(request));
                            }
                        }
                        std::vector<const clang::CXXRecordDecl*> pending{record};
                        std::set<const clang::CXXRecordDecl*> seen;
                        while (!pending.empty())
                        {
                            const auto* current = pending.back();
                            pending.pop_back();
                            if (!seen.insert(current).second)
                            {
                                continue;
                            }
                            // X3-03: the implicit members of a record with virtual bases are adapter targets too.
                            //     / Los miembros implicitos de un record con bases virtuales tambien son destinos.
                            if (current == record && record->getNumVBases() != 0 && ast_->hasSema())
                            {
                                postParseSema().ForceDeclarationOfImplicitMembers(
                                    const_cast<clang::CXXRecordDecl*>(record));
                            }
                            // X2: also the instantiated specializations of member templates whose parameters all
                            //     have defaults. / Tambien esas especializaciones.
                            std::vector<const clang::CXXMethodDecl*> currentMethods(current->method_begin(),
                                                                                    current->method_end());
                            for (const auto* specialization :
                                 defaultedMemberSpecializations(*current, ast_->hasSema() ? &postParseSema() : nullptr))
                            {
                                currentMethods.push_back(specialization);
                            }
                            for (const auto* method : currentMethods)
                            {
                                const auto usr = declarationUsr(method);
                                if (!usr)
                                {
                                    continue;
                                }
                                auto symbol = cppMemberThunkSymbol(*recordUsr, *usr);
                                if (wanted.contains(symbol) && found.insert(symbol).second)
                                {
                                    requests.push_back({std::move(symbol), record, method});
                                }
                                // X3b: non-virtual base call thunk (`self->Base::m(args)`). / Adaptador no virtual.
                                if (!method->isStatic() && !llvm::isa<clang::CXXConstructorDecl>(method) &&
                                    !llvm::isa<clang::CXXDestructorDecl>(method))
                                {
                                    auto nonVirtualSymbol =
                                        cppNonVirtualMemberThunkSymbol(cppMemberThunkSymbol(*recordUsr, *usr));
                                    if (wanted.contains(nonVirtualSymbol) && found.insert(nonVirtualSymbol).second)
                                    {
                                        Request request{std::move(nonVirtualSymbol), record, method};
                                        request.nonVirtual = true;
                                        requests.push_back(std::move(request));
                                    }
                                }
                                // X3-03: the lifetime adapters of a record with virtual bases. / Los adaptadores de
                                // vida
                                //     de un record con bases virtuales.
                                if (current == record && record->getNumVBases() != 0 &&
                                    (llvm::isa<clang::CXXConstructorDecl>(method) ||
                                     llvm::isa<clang::CXXDestructorDecl>(method)))
                                {
                                    const auto memberUsr = method->isImplicit()
                                                               ? std::string(llvm::isa<clang::CXXDestructorDecl>(method)
                                                                                 ? "#implicit-dtor"
                                                                                 : "#implicit-ctor")
                                                               : *usr;
                                    auto adapter = cppVirtualBaseLifetimeSymbol(*recordUsr, memberUsr);
                                    if (wanted.contains(adapter) && found.insert(adapter).second)
                                    {
                                        requests.push_back({std::move(adapter), record, method, false, nullptr,
                                                            method->getNumParams(), false, false, true});
                                    }
                                    // DV1: a constructor called with fewer arguments than it declares (T19-006) has
                                    //     a lifetime adapter per number of written arguments, named after the
                                    //     default-argument adapter's identity; Clang supplies the remaining
                                    //     defaults.
                                    if (llvm::isa<clang::CXXConstructorDecl>(method) && !method->isImplicit())
                                    {
                                        const bool methodByValue = hasByValueRecordParam(*method);
                                        for (const auto arity : defaultArities(*method))
                                        {
                                            auto defaulted = cppVirtualBaseLifetimeSymbol(
                                                *recordUsr, cppDefaultArgumentThunkUsr(*usr, arity));
                                            if (wanted.contains(defaulted) && found.insert(defaulted).second)
                                            {
                                                requests.push_back({std::move(defaulted), record, method, false,
                                                                    nullptr, arity, methodByValue, false, true});
                                            }
                                        }
                                    }
                                }
                                // T19-006: the record's own methods with default arguments. / Los propios.
                                // ID1: and the inherited ones, called on the derived object. / Y los heredados.
                                // L01: also constructors/methods taking non-trivial records by value.
                                if (current == record || !llvm::isa<clang::CXXConstructorDecl>(method))
                                {
                                    const bool methodByValue = hasByValueRecordParam(*method);
                                    for (const auto arity : defaultArities(*method))
                                    {
                                        auto adapter = cppDefaultArgumentThunkSymbol(*recordUsr, *usr, arity);
                                        if (wanted.contains(adapter) && found.insert(adapter).second)
                                        {
                                            requests.push_back({std::move(adapter), record, method, false, nullptr,
                                                                arity, methodByValue});
                                        }
                                        if (!method->isStatic() && !llvm::isa<clang::CXXConstructorDecl>(method) &&
                                            !llvm::isa<clang::CXXDestructorDecl>(method))
                                        {
                                            auto nonVirtualDefault = cppNonVirtualMemberThunkSymbol(
                                                cppDefaultArgumentThunkSymbol(*recordUsr, *usr, arity));
                                            if (wanted.contains(nonVirtualDefault) &&
                                                found.insert(nonVirtualDefault).second)
                                            {
                                                Request request{std::move(nonVirtualDefault),
                                                                record,
                                                                method,
                                                                false,
                                                                nullptr,
                                                                arity,
                                                                methodByValue};
                                                request.nonVirtual = true;
                                                requests.push_back(std::move(request));
                                            }
                                        }
                                    }
                                }
                                // T12-004: an own member operator, called as a free function.
                                // X2: a conversion operator too. / Tambien un operador de conversion.
                                // X2: an inherited operator too, called on the derived object. / Tambien un operador
                                //     heredado, llamado sobre el objeto derivado.
                                // CS1: the subscript adapter of a conversion to an arithmetic pointer. / El adaptador
                                //     de subindice de una conversion a puntero aritmetico.
                                if (llvm::isa<clang::CXXConversionDecl>(method))
                                {
                                    if (auto subscriptSymbol =
                                            cppMemberOperatorSymbol(*recordUsr, *usr + "#conv-subscript");
                                        wanted.contains(subscriptSymbol) && found.insert(subscriptSymbol).second)
                                    {
                                        Request request{std::move(subscriptSymbol), record, method};
                                        request.conversionSubscript = true;
                                        requests.push_back(std::move(request));
                                    }
                                }
                                // IC1: inherited conversion operators (e.g. b3Quaternion inheriting
                                // b3QuadWord::operator
                                //     b3Scalar*()) also need member-operator thunks on the derived record.
                                if (!method->isOverloadedOperator() && !llvm::isa<clang::CXXConversionDecl>(method))
                                {
                                    continue;
                                }
                                auto operatorSymbol = cppMemberOperatorSymbol(*recordUsr, *usr);
                                if (wanted.contains(operatorSymbol) && found.insert(operatorSymbol).second)
                                {
                                    requests.push_back({std::move(operatorSymbol), record, method, true});
                                }
                                auto inequalitySymbol = cppMemberOperatorSymbol(*recordUsr, *usr + "#rewritten-ne");
                                if (method->getOverloadedOperator() == clang::OO_EqualEqual &&
                                    wanted.contains(inequalitySymbol) && found.insert(inequalitySymbol).second)
                                {
                                    Request request{std::move(inequalitySymbol), record, method, true};
                                    request.negated = true;
                                    requests.push_back(std::move(request));
                                }
                            }
                            for (const auto& base : current->bases())
                            {
                                if (const auto* baseRecord = base.getType()->getAsCXXRecordDecl();
                                    baseRecord && baseRecord->isCompleteDefinition())
                                {
                                    pending.push_back(baseRecord);
                                }
                            }
                        }
                        // EN: HN1. The heap adapters of the record: its delete, and a heap creation for each symbol a
                        //     constructor member can have (its own, a default-argument adapter, a virtual-base
                        //     lifetime adapter).
                        // ES: HN1. Los adaptadores de heap del record: su delete, y una creacion en el heap por cada
                        //     simbolo que puede tener un miembro constructor.
                        if (auto deleter = cppHeapDeleteSymbol(*recordUsr);
                            wanted.contains(deleter) && found.insert(deleter).second)
                        {
                            Request request{std::move(deleter), record, nullptr};
                            request.heapDelete = true;
                            requests.push_back(std::move(request));
                        }
                        for (const auto* constructor : record->ctors())
                        {
                            if (constructor->isDeleted() || constructor->isDependentContext())
                            {
                                continue;
                            }
                            const auto constructorUsr = constructor->isImplicit()
                                                            ? std::optional<std::string>("#implicit-ctor")
                                                            : declarationUsr(constructor);
                            if (!constructorUsr)
                            {
                                continue;
                            }
                            std::vector<std::pair<std::string, std::size_t>> symbols;
                            std::string mangled;
                            llvm::raw_string_ostream mangledStream(mangled);
                            heapMangler->mangleName(clang::GlobalDecl(constructor, clang::Ctor_Complete),
                                                    mangledStream);
                            symbols.emplace_back(mangledStream.str(), constructor->getNumParams());
                            symbols.emplace_back(cppVirtualBaseLifetimeSymbol(*recordUsr, *constructorUsr),
                                                 constructor->getNumParams());
                            if (!constructor->isImplicit())
                            {
                                for (const auto arity : defaultArities(*constructor))
                                {
                                    symbols.emplace_back(
                                        cppDefaultArgumentThunkSymbol(*recordUsr, *constructorUsr, arity), arity);
                                    symbols.emplace_back(
                                        cppVirtualBaseLifetimeSymbol(
                                            *recordUsr, cppDefaultArgumentThunkUsr(*constructorUsr, arity)),
                                        arity);
                                }
                            }
                            const bool ctorByValue = hasByValueRecordParam(*constructor);
                            for (const auto& [symbol, arity] : symbols)
                            {
                                if (auto heap = cppHeapConstructSymbol(symbol);
                                    wanted.contains(heap) && found.insert(heap).second)
                                {
                                    Request request{std::move(heap), record, constructor, false,
                                                    nullptr,         arity,  ctorByValue};
                                    request.heapNew = true;
                                    requests.push_back(std::move(request));
                                }
                            }
                        }
                        // X2: the member adapters of the record's member function template specializations. /
                        //     Los adaptadores de miembro de sus especializaciones de plantillas de funcion miembro.
                        for (const auto* member : record->decls())
                        {
                            if (const auto* memberTemplate = llvm::dyn_cast<clang::FunctionTemplateDecl>(member))
                            {
                                for (const auto* specialization : memberTemplate->specializations())
                                {
                                    if (const auto* method = llvm::dyn_cast<clang::CXXMethodDecl>(specialization))
                                    {
                                        if (const auto methodUsr = declarationUsr(method))
                                        {
                                            auto symbol = cppMemberOperatorSymbol(*recordUsr, *methodUsr);
                                            if (wanted.contains(symbol) && found.insert(symbol).second)
                                            {
                                                requests.push_back({std::move(symbol), record, method, true});
                                            }
                                            auto factory = cppMemberOperatorSymbol(*recordUsr, *methodUsr + "#factory");
                                            if (wanted.contains(factory) && found.insert(factory).second)
                                            {
                                                Request request{std::move(factory), record, method, true};
                                                request.factoryResult = true;
                                                requests.push_back(std::move(request));
                                            }
                                        }
                                    }
                                }
                            }
                        }
                    }
                    visit(*record);
                }
                else if (llvm::isa<clang::NamespaceDecl>(declaration) ||
                         llvm::isa<clang::LinkageSpecDecl>(declaration) || llvm::isa<clang::ExportDecl>(declaration))
                {
                    visit(*llvm::cast<clang::DeclContext>(declaration));
                }
                // T19-006: a free function with default arguments. / Una funcion libre con predeterminados.
                else if (const auto* function = llvm::dyn_cast<clang::FunctionDecl>(declaration);
                         function && !llvm::isa<clang::CXXMethodDecl>(function) && !function->isDependentContext())
                {
                    const auto usr = declarationUsr(function);
                    if (usr)
                    {
                        for (const auto arity : defaultArities(*function))
                        {
                            auto adapter = cppDefaultArgumentThunkSymbol("#function", *usr, arity);
                            if (wanted.contains(adapter) && found.insert(adapter).second)
                            {
                                requests.push_back({std::move(adapter), nullptr, nullptr, false, function, arity});
                            }
                        }
                    }
                    // X2-05: the by-value adapter. / El adaptador por valor.
                    if (usr)
                    {
                        if (auto adapter = cppByValueThunkSymbol(*usr);
                            wanted.contains(adapter) && found.insert(adapter).second)
                        {
                            requests.push_back({std::move(adapter), nullptr, nullptr, false, function,
                                                function->getNumParams(), true});
                        }
                    }
                    // X2-05: the in-place return adapter. / El adaptador de retorno en sitio.
                    if (usr)
                    {
                        if (auto adapter = cppReturnThunkSymbol(*usr);
                            wanted.contains(adapter) && found.insert(adapter).second)
                        {
                            requests.push_back({std::move(adapter), nullptr, nullptr, false, function,
                                                function->getNumParams(), true, true});
                        }
                    }
                    // X2: the negating adapter of a C++20 `!=` rewritten from this `==`. / El adaptador que niega.
                    if (usr)
                    {
                        if (auto adapter = cppMemberOperatorSymbol("#free-ne", *usr);
                            wanted.contains(adapter) && found.insert(adapter).second)
                        {
                            Request request{std::move(adapter),      nullptr, nullptr, false, function,
                                            function->getNumParams()};
                            request.negated = true;
                            requests.push_back(std::move(request));
                        }
                    }
                    // X2: the adapters of the relational operators rewritten from this `<=>`. / Los adaptadores de
                    //     los operadores relacionales reescritos desde este `<=>`.
                    if (usr)
                    {
                        for (const std::string_view spelling : {"<", "<=", ">", ">="})
                        {
                            if (auto adapter = cppMemberOperatorSymbol("#free-rel" + std::string(spelling), *usr);
                                wanted.contains(adapter) && found.insert(adapter).second)
                            {
                                Request request{std::move(adapter),      nullptr, nullptr, false, function,
                                                function->getNumParams()};
                                request.rewrittenComparison = std::string(spelling);
                                requests.push_back(std::move(request));
                            }
                        }
                    }
                }
                // X2-05: the instantiated specializations of a function template too (`wrap<int>`), whose
                //     adapters the projection names as for any free function. / Tambien las especializaciones
                //     instanciadas de una plantilla de funcion.
                else if (const auto* functionTemplate = llvm::dyn_cast<clang::FunctionTemplateDecl>(declaration))
                {
                    for (const auto* function : functionTemplate->specializations())
                    {
                        if (function == nullptr || llvm::isa<clang::CXXMethodDecl>(function) ||
                            function->isDependentContext())
                        {
                            continue;
                        }
                        const auto usr = declarationUsr(function);
                        if (usr)
                        {
                            for (const auto arity : defaultArities(*function))
                            {
                                auto adapter = cppDefaultArgumentThunkSymbol("#function", *usr, arity);
                                if (wanted.contains(adapter) && found.insert(adapter).second)
                                {
                                    requests.push_back({std::move(adapter), nullptr, nullptr, false, function, arity});
                                }
                            }
                        }
                        // X2-05: the by-value adapter. / El adaptador por valor.
                        if (usr)
                        {
                            if (auto adapter = cppByValueThunkSymbol(*usr);
                                wanted.contains(adapter) && found.insert(adapter).second)
                            {
                                requests.push_back({std::move(adapter), nullptr, nullptr, false, function,
                                                    function->getNumParams(), true});
                            }
                        }
                        // X2-05: the in-place return adapter. / El adaptador de retorno en sitio.
                        if (usr)
                        {
                            if (auto adapter = cppReturnThunkSymbol(*usr);
                                wanted.contains(adapter) && found.insert(adapter).second)
                            {
                                requests.push_back({std::move(adapter), nullptr, nullptr, false, function,
                                                    function->getNumParams(), true, true});
                            }
                        }
                        // X2: the negating adapter of a C++20 `!=` rewritten from this `==`. / El adaptador que niega.
                        if (usr)
                        {
                            if (auto adapter = cppMemberOperatorSymbol("#free-ne", *usr);
                                wanted.contains(adapter) && found.insert(adapter).second)
                            {
                                Request request{std::move(adapter),      nullptr, nullptr, false, function,
                                                function->getNumParams()};
                                request.negated = true;
                                requests.push_back(std::move(request));
                            }
                        }
                        // X2: the adapters of the relational operators rewritten from this `<=>`. / Los adaptadores de
                        //     los operadores relacionales reescritos desde este `<=>`.
                        if (usr)
                        {
                            for (const std::string_view spelling : {"<", "<=", ">", ">="})
                            {
                                if (auto adapter = cppMemberOperatorSymbol("#free-rel" + std::string(spelling), *usr);
                                    wanted.contains(adapter) && found.insert(adapter).second)
                                {
                                    Request request{std::move(adapter),      nullptr, nullptr, false, function,
                                                    function->getNumParams()};
                                    request.rewrittenComparison = std::string(spelling);
                                    requests.push_back(std::move(request));
                                }
                            }
                        }
                    }
                }
            }
        };
        visit(*context.getTranslationUnitDecl());
        for (const auto& symbol : wanted)
        {
            const auto types = cppDynamicTypeTestUsrs(symbol);
            if (!types)
            {
                continue;
            }
            const auto* sourceTag = findTagByUsrLocked(types->first);
            const auto* targetTag = findTagByUsrLocked(types->second);
            const auto* sourceRecord = sourceTag ? llvm::dyn_cast<clang::CXXRecordDecl>(sourceTag) : nullptr;
            const auto* targetRecord = targetTag ? llvm::dyn_cast<clang::CXXRecordDecl>(targetTag) : nullptr;
            if (!sourceRecord || !targetRecord || !sourceRecord->getDefinition() || !targetRecord->getDefinition())
            {
                continue;
            }
            Request request{symbol, sourceRecord->getDefinition(), nullptr};
            request.dynamicTarget = targetRecord->getDefinition();
            requests.push_back(std::move(request));
        }
        // UM1: a library requests the adapter of every member. A member of a class template specialization that its
        //     template declares without defining it anywhere in this translation unit has no definition an implicit
        //     instantiation could provide, so its adapter would leave the library's adapter object with a reference
        //     no program resolves. It is left out; a program that calls such a member requests its adapter itself.
        if (allMembers)
        {
            std::vector<Request> kept;
            for (auto& request : requests)
            {
                if (request.method == nullptr || !undefinedTemplateMember(*request.method))
                {
                    kept.push_back(std::move(request));
                }
            }
            requests = std::move(kept);
        }
        if (requests.empty())
        {
            return true;
        }
        clang::PrintingPolicy policy(context.getLangOpts());
        policy.SuppressTagKeyword = false;
        policy.FullyQualifiedName = true;
        std::vector<std::pair<std::size_t, std::string>> snippets;
        std::set<std::string> written;
        for (std::size_t requestIndex = 0; requestIndex < requests.size(); ++requestIndex)
        {
            const auto& request = requests[requestIndex];
            const auto* method = request.method;
            const auto& name = request.symbol;
            if (request.throwValue)
            {
                const auto spelling = clang::QualType(context.getCanonicalTagType(request.record)).getAsString(policy);
                if (spelling.find("(anonymous") != std::string::npos ||
                    spelling.find("(unnamed") != std::string::npos || spelling.find("(lambda") != std::string::npos ||
                    !written.insert(name).second)
                {
                    continue;
                }
                snippets.emplace_back(requestIndex, "using " + name + "_type = " + spelling +
                                                        ";\nextern \"C\" inline void " + name + "(" +
                                                        (request.throwConstValue ? "const " : "") + name +
                                                        "_type* value) { throw *value; }\n");
                continue;
            }
            if (request.exceptionDescriptor)
            {
                const auto spelling = clang::QualType(context.getCanonicalTagType(request.record)).getAsString(policy);
                if (spelling.find("(anonymous") != std::string::npos ||
                    spelling.find("(unnamed") != std::string::npos || spelling.find("(lambda") != std::string::npos ||
                    !written.insert(name).second)
                {
                    continue;
                }
                snippets.emplace_back(requestIndex, "using " + name + "_type = " + spelling + ";\nextern \"C\" void " +
                                                        name + "_probe();\nextern \"C\" inline void " + name +
                                                        "() { try { " + name + "_probe(); } catch (" + name +
                                                        "_type&) {} }\n");
                continue;
            }
            if (request.dynamicTarget != nullptr)
            {
                const auto sourceType =
                    clang::QualType(context.getCanonicalTagType(request.record)).getAsString(policy);
                const auto targetType =
                    clang::QualType(context.getCanonicalTagType(request.dynamicTarget)).getAsString(policy);
                if (!written.insert(name).second)
                {
                    continue;
                }
                snippets.emplace_back(requestIndex, "using " + name + "_source = " + sourceType + ";\n" + "using " +
                                                        name + "_target = " + targetType + ";\n" +
                                                        "extern \"C\" inline const void* " + name +
                                                        "(const void* p) { return " + "dynamic_cast<const " + name +
                                                        "_target*>(static_cast<const " + name + "_source*>(p)); }\n");
                continue;
            }
            // CS1: `&(*self)[i]` subscripts the pointer the record converts to, as `v[i]` does in C++. / Indexa el
            //     puntero al que convierte el record, como `v[i]` en C++.
            if (request.conversionSubscript)
            {
                const auto* conversion = llvm::dyn_cast<clang::CXXConversionDecl>(method);
                if (!conversion)
                {
                    continue;
                }
                const auto spelling = clang::QualType(context.getCanonicalTagType(request.record)).getAsString(policy);
                const auto element =
                    conversion->getConversionType()->getPointeeType().getCanonicalType().getAsString(policy);
                if (spelling.find("(anonymous") != std::string::npos ||
                    spelling.find("(unnamed") != std::string::npos || spelling.find("(lambda") != std::string::npos ||
                    !written.insert(name).second)
                {
                    continue;
                }
                const std::string constSelf = conversion->isConst() ? "const " : "";
                snippets.emplace_back(requestIndex, "using " + name + "_s = " + spelling + ";\nusing " + name +
                                                        "_e = " + element + ";\nextern \"C\" inline " + name + "_e* " +
                                                        name + "(" + constSelf + name +
                                                        "_s* self, int i) { return &(*self)[i]; }\n");
                continue;
            }
            // HN1: `delete self`, with the record named by its canonical spelling. / Con el record por su escritura.
            if (request.heapDelete)
            {
                const auto spelling = clang::QualType(context.getCanonicalTagType(request.record)).getAsString(policy);
                if (spelling.find("(anonymous") != std::string::npos ||
                    spelling.find("(unnamed") != std::string::npos || spelling.find("(lambda") != std::string::npos ||
                    !written.insert(name).second)
                {
                    continue;
                }
                snippets.emplace_back(requestIndex, "using " + name + "_s = " + spelling +
                                                        ";\nextern \"C\" inline void " + name + "(" + name +
                                                        "_s* self) { delete self; }\n");
                continue;
            }
            // EN: T19-006. The call names the function or method with only the written arguments, so Clang's overload
            //     resolution and default arguments apply as in a C++ call. A free function or static method adapter
            //     has the callee's own parameters and result; an instance method adapter has the member adapter's
            //     physical ABI (self first, a class result in memory after it, a reference as its address).
            // ES: T19-006. La llamada nombra la funcion o el metodo solo con los argumentos escritos, asi que la
            //     resolucion de sobrecarga y los predeterminados de Clang se aplican como en una llamada C++. El
            //     adaptador de una funcion libre o un metodo estatico tiene los parametros y el resultado del
            //     llamado; el de un metodo de instancia, el ABI fisico del adaptador de miembro.
            if (request.defaultArity)
            {
                const clang::FunctionDecl* callee =
                    method ? static_cast<const clang::FunctionDecl*>(method) : request.function;
                if (!callee || *request.defaultArity > callee->getNumParams())
                {
                    continue;
                }
                std::string aliases;
                bool spellable = true;
                const auto alias = [&](std::string suffix, clang::QualType type)
                {
                    const auto aliasName = name + "_" + suffix;
                    const auto spelling = type.getCanonicalType().getAsString(policy);
                    if (spelling.find("(anonymous") != std::string::npos ||
                        spelling.find("(unnamed") != std::string::npos || spelling.find("(lambda") != std::string::npos)
                    {
                        spellable = false;
                    }
                    aliases += "using " + aliasName + " = " + spelling + ";\n";
                    return aliasName;
                };
                const auto* constructor = method ? llvm::dyn_cast<clang::CXXConstructorDecl>(method) : nullptr;
                const bool instance = method && !method->isStatic() && !constructor;
                const auto result = callee->getReturnType();
                const bool classResult = instance && result->isRecordType();
                const bool referenceResult = instance && result->isLValueReferenceType();
                std::string parameters;
                std::string arguments;
                // EN: T19-006. A constructor adapter constructs in the storage at self through a placement new of
                //     its own tag, which no header declares, and returns self as a Microsoft constructor does.
                // ES: T19-006. Un adaptador de constructor construye en el almacenamiento de self con un placement
                //     new de su propia etiqueta, que ningun encabezado declara, y devuelve self como un constructor
                //     de Microsoft.
                std::string selfType;
                if (constructor)
                {
                    selfType = alias("s", context.getCanonicalTagType(request.record));
                    parameters = selfType + "* self";
                }
                if (instance)
                {
                    selfType = alias("s", context.getCanonicalTagType(request.record));
                    parameters = std::string(method->isConst() ? "const " : "") + selfType + "* self";
                    if (classResult)
                    {
                        parameters += ", " + alias("r", result) + "* out";
                    }
                }
                for (std::size_t index = 0; index < *request.defaultArity; ++index)
                {
                    auto type = callee->getParamDecl(static_cast<unsigned>(index))->getType();
                    // X2-05: a non-trivial record by value arrives by `const T&`. / Llega por `const T&`.
                    if (request.byValueReferences && cppNonTrivialRecordValue(type))
                    {
                        type = cppByValueAdapterType(context, type);
                    }
                    const auto parameterAlias = alias("p" + std::to_string(index), type);
                    if (!parameters.empty())
                    {
                        parameters += ", ";
                    }
                    if (index)
                    {
                        arguments += ", ";
                    }
                    parameters += parameterAlias + " a" + std::to_string(index);
                    arguments += type->isRValueReferenceType()
                                     ? "static_cast<" + parameterAlias + ">(a" + std::to_string(index) + ")"
                                     : "a" + std::to_string(index);
                }
                std::string call;
                // X3-03: the caller's storage needs no placement delete (no C++ cleanup or personality). / El
                //     almacenamiento del llamador no necesita placement delete.
                const std::string placeTag = request.callerStorage ? "__nsc_cpp_result_place_t" : "__nsc_cpp_place_t";
                // HN1: a heap adapter is C++'s new expression. / Un adaptador de heap es la expresion new de C++.
                if (constructor && request.heapNew)
                {
                    call = "new " + selfType + "(" + arguments + ")";
                }
                else if (constructor)
                {
                    call = "::new (static_cast<void*>(self), " + placeTag + "{}) " + selfType + "(" + arguments + ")";
                }
                else if (instance && request.nonVirtual)
                {
                    if (method->getAccess() == clang::AS_protected)
                    {
                        const std::string accessor = name + "_nv";
                        aliases += "struct " + accessor + " : " + selfType + " { using " + selfType +
                                   "::" + method->getNameAsString() + "; };\n";
                        call = "static_cast<" + std::string(method->isConst() ? "const " : "") + accessor +
                               "*>(self)->" + accessor + "::" + method->getNameAsString() + "(" + arguments + ")";
                    }
                    else
                    {
                        call = "self->" + selfType + "::" + method->getNameAsString() + "(" + arguments + ")";
                    }
                }
                else if (instance && method->getAccess() == clang::AS_protected)
                {
                    const std::string accessor = name + "_pa";
                    aliases += "struct " + accessor + " : " + selfType + " { using " + selfType +
                               "::" + method->getNameAsString() + "; };\n";
                    call = "static_cast<" + std::string(method->isConst() ? "const " : "") + accessor + "*>(self)->" +
                           method->getNameAsString() + "(" + arguments + ")";
                }
                else if (instance)
                {
                    call = "self->" + method->getNameAsString() + "(" + arguments + ")";
                }
                else if (method)
                {
                    call = alias("o", context.getCanonicalTagType(method->getParent())) +
                           "::" + method->getNameAsString() + "(" + arguments + ")";
                }
                else
                {
                    // STL: a function template specialization (`make_unique<int, int>`) is called with its
                    //     template arguments, which a call cannot always deduce. / Una especializacion de
                    //     plantilla de funcion se llama con sus argumentos de plantilla.
                    std::string templateArguments;
                    if (const auto* specializationArguments = callee->getTemplateSpecializationArgs())
                    {
                        clang::PrintingPolicy printing(context.getLangOpts());
                        printing.SuppressTagKeyword = true;
                        printing.FullyQualifiedName = true;
                        llvm::raw_string_ostream stream(templateArguments);
                        // Only the arguments before the first pack: the pack and what follows it are deduced from
                        //     the call. / Solo los anteriores al primer paquete; el resto se deduce de la llamada.
                        std::vector<clang::TemplateArgument> leading;
                        for (const auto& argument : specializationArguments->asArray())
                        {
                            if (argument.getKind() == clang::TemplateArgument::Pack)
                            {
                                break;
                            }
                            leading.push_back(argument);
                        }
                        if (leading.size() != specializationArguments->size())
                        {
                            clang::printTemplateArgumentList(stream, leading, printing);
                        }
                        else
                        {
                            clang::printTemplateArgumentList(stream, specializationArguments->asArray(), printing);
                        }
                    }
                    call = "::" + callee->getQualifiedNameAsString() + templateArguments + "(" + arguments + ")";
                }
                std::string resultType = "void";
                std::string body = call + ";";
                if (constructor && request.heapNew)
                {
                    resultType = selfType + "*";
                    body = "return " + call + ";";
                }
                else if (constructor)
                {
                    resultType = selfType + "*";
                    body = "return " + call + ";";
                    if (request.callerStorage)
                    {
                        aliases =
                            "#ifndef NSC_CPP_RESULT_PLACE_TAG\n#define NSC_CPP_RESULT_PLACE_TAG\n"
                            "struct __nsc_cpp_result_place_t {};\n"
                            "inline void* operator new(decltype(sizeof 0), void* p, __nsc_cpp_result_place_t) noexcept "
                            "{ return p; }\n#endif\n" +
                            aliases;
                    }
                    else
                    {
                        aliases =
                            "#ifndef NSC_CPP_PLACE_TAG\n#define NSC_CPP_PLACE_TAG\nstruct __nsc_cpp_place_t {};\n"
                            "inline void* operator new(decltype(sizeof 0), void* p, __nsc_cpp_place_t) noexcept "
                            "{ return p; }\ninline void operator delete(void*, void*, __nsc_cpp_place_t) noexcept {}\n"
                            "#endif\n" +
                            aliases;
                    }
                }
                else if (request.factoryResult)
                {
                    // EN: X2-05. `T* a(T* self, ...) { return ::new (self, tag) T(f(...)); }`: the prvalue initializes
                    //     the object at self (guaranteed elision). The tag has no matching placement delete: the
                    //     storage is the caller's, so an exception from f passes through without a cleanup or a C++
                    //     personality.
                    // ES: X2-05. El prvalue inicializa el objeto en self (elision garantizada). La etiqueta no tiene
                    //     placement delete: el almacenamiento es del llamador, asi una excepcion de f pasa sin limpieza
                    //     ni personalidad C++.
                    const auto factoryType = alias("s", result);
                    parameters = factoryType + "* self" + (parameters.empty() ? std::string{} : ", " + parameters);
                    resultType = factoryType + "*";
                    body = "return ::new (static_cast<void*>(self), __nsc_cpp_result_place_t{}) " + factoryType + "(" +
                           call + ");";
                    aliases =
                        "#ifndef NSC_CPP_RESULT_PLACE_TAG\n#define NSC_CPP_RESULT_PLACE_TAG\n"
                        "struct __nsc_cpp_result_place_t {};\n"
                        "inline void* operator new(decltype(sizeof 0), void* p, __nsc_cpp_result_place_t) noexcept "
                        "{ return p; }\n#endif\n" +
                        aliases;
                }
                // X2-05: a non-trivial record result is constructed at out (guaranteed elision). / Un resultado record
                //     no trivial se construye en out.
                else if (classResult && cppNonTrivialRecordValue(result))
                {
                    body = "::new (static_cast<void*>(out), __nsc_cpp_result_place_t{}) " + alias("x", result) + "(" +
                           call + ");";
                    aliases =
                        "#ifndef NSC_CPP_RESULT_PLACE_TAG\n#define NSC_CPP_RESULT_PLACE_TAG\n"
                        "struct __nsc_cpp_result_place_t {};\n"
                        "inline void* operator new(decltype(sizeof 0), void* p, __nsc_cpp_result_place_t) noexcept "
                        "{ return p; }\n#endif\n" +
                        aliases;
                }
                else if (classResult)
                {
                    body = "auto&& r = " + call + "; __builtin_memcpy(out, &r, sizeof(r));";
                }
                else if (referenceResult)
                {
                    resultType = alias("q", result.getNonReferenceType()) + "*";
                    body = "return &" + call + ";";
                }
                else if (!result->isVoidType())
                {
                    resultType = alias("r", result);
                    body = "return " + call + ";";
                }
                // X2: a rewritten `!=` negates the `==` it calls. / Un `!=` reescrito niega el `==` que llama.
                if (request.negated)
                {
                    resultType = "bool";
                    body = "return !(" + call + ");";
                }
                if (!request.rewrittenComparison.empty())
                {
                    resultType = "bool";
                    body = "return (" + call + ") " + request.rewrittenComparison + " 0;";
                }
                if (!spellable || !written.insert(name).second)
                {
                    continue;
                }
                snippets.emplace_back(requestIndex, aliases + "extern \"C\" inline " + resultType + " " + name + "(" +
                                                        parameters + ") { " + body + " }\n");
                continue;
            }
            // EN: Every type is named through an alias of its canonical spelling, so a function pointer or an
            //     array type spells correctly. A type without a spelling (anonymous, local, lambda) has no
            //     NativeSharp identity either, so no projected member uses it; its adapter is skipped.
            // ES: Cada tipo se nombra con un alias de su escritura canonica, asi un puntero a funcion o un array
            //     se escriben bien. Un tipo sin escritura (anonimo, local, lambda) tampoco tiene identidad
            //     NativeSharp, asi que ningun miembro proyectado lo usa; su adaptador se omite.
            std::string aliases;
            bool spellable = true;
            const auto alias = [&](std::string suffix, clang::QualType type)
            {
                const auto aliasName = name + "_" + suffix;
                const auto spelling = type.getCanonicalType().getAsString(policy);
                if (spelling.find("(anonymous") != std::string::npos ||
                    spelling.find("(unnamed") != std::string::npos || spelling.find("(lambda") != std::string::npos)
                {
                    spellable = false;
                }
                aliases += "using " + aliasName + " = " + spelling + ";\n";
                return aliasName;
            };
            const auto* owner = method->getParent();
            const auto self = alias("s", context.getCanonicalTagType(request.record));
            const auto ownerType = alias("o", context.getCanonicalTagType(owner));
            const auto result = method->getReturnType();
            const auto resultAlias = alias("r", result);
            std::string parameterTypes;
            std::string parameters =
                std::string(method->isConst() ? "const " : "") + self + (request.freeOperator ? "& self" : "* self");
            const bool classResult = !request.freeOperator && result->isRecordType();
            const bool referenceResult = !request.freeOperator && result->isLValueReferenceType();
            if (request.factoryResult)
            {
                parameters = resultAlias + "* out, " + parameters;
            }
            else if (classResult)
            {
                parameters += ", " + resultAlias + "* out";
            }
            std::string arguments;
            for (unsigned i = 0; i < method->getNumParams(); ++i)
            {
                const auto type = method->getParamDecl(i)->getType();
                const auto index = std::to_string(i);
                const auto parameterAlias = alias("p" + index, type);
                if (i)
                {
                    parameterTypes += ", ";
                    arguments += ", ";
                }
                parameterTypes += parameterAlias;
                // X2: an inherited operator takes the derived operand. / Un operador heredado toma el derivado.
                const auto operand =
                    request.freeOperator ? inheritedOperand(type, *owner, *request.record, context) : type;
                parameters += ", " + (operand == type ? parameterAlias : alias("d" + index, operand)) + " a" + index;
                arguments +=
                    type->isRValueReferenceType() ? "static_cast<" + parameterAlias + ">(a" + index + ")" : "a" + index;
            }
            if (!spellable || !written.insert(name).second)
            {
                continue;
            }
            // UD1: the member is named through the record the adapter is for (`&Derived::get`), so a base member
            //     that a public `using Base::get;` exposes passes the access check; its type stays `Owner::*`.
            // EN: The member is named by a pointer to member of its own class, cast to its exact type: overload
            //     resolution cannot choose another member of the same name, and the call through the pointer
            //     keeps virtual dispatch and converts self to the declaring base as Clang does.
            // ES: El miembro se nombra con un puntero a miembro de su propia clase, convertido a su tipo exacto:
            //     la resolucion de sobrecarga no puede elegir otro miembro del mismo nombre, y la llamada por el
            //     puntero conserva el despacho virtual y convierte self a la base declarante como lo hace Clang.
            // X1-05: an `&&` method is named with its qualifier and called on self as an xvalue, as on a temporary.
            //     / Un metodo `&&` se nombra con su calificador y se llama sobre self como xvalue.
            const bool rvalueReceiver = method->getRefQualifier() == clang::RQ_RValue;
            // X2: a member function template specialization is named with its template arguments (`size<double>`),
            //     which its function type may not deduce. / Una especializacion de plantilla miembro se nombra con sus
            //     argumentos de plantilla.
            std::string memberName = method->getNameAsString();
            if (const auto* templateArguments = method->getTemplateSpecializationArgs())
            {
                std::string spelled;
                llvm::raw_string_ostream stream(spelled);
                clang::printTemplateArgumentList(stream, templateArguments->asArray(), policy);
                memberName += stream.str();
            }
            // MC6: a member with a calling convention other than the default for members (`__vectorcall`) has a
            //     pointer-to-member type that carries it; without it the cast does not compile and no adapter is
            //     emitted.
            std::string convention;
            if (const auto* type = method->getType()->getAs<clang::FunctionType>();
                type && type->getCallConv() != context.getDefaultCallingConvention(method->isVariadic(), true))
            {
                switch (type->getCallConv())
                {
                case clang::CC_C:
                    convention = "__cdecl ";
                    break;
                case clang::CC_X86StdCall:
                    convention = "__stdcall ";
                    break;
                case clang::CC_X86FastCall:
                    convention = "__fastcall ";
                    break;
                case clang::CC_X86ThisCall:
                    convention = "__thiscall ";
                    break;
                case clang::CC_X86VectorCall:
                    convention = "__vectorcall ";
                    break;
                case clang::CC_X86RegCall:
                    convention = "__regcall ";
                    break;
                default:
                    break;
                }
            }
            std::string call;
            if (request.nonVirtual && !request.freeOperator)
            {
                if (method->getAccess() == clang::AS_protected)
                {
                    const std::string accessor = name + "_nv";
                    aliases += "struct " + accessor + " : " + self + " { using " + self + "::" + memberName + "; };\n";
                    call = "static_cast<" + std::string(method->isConst() ? "const " : "") + accessor + "*>(self)->" +
                           accessor + "::" + memberName + "(" + arguments + ")";
                }
                else
                {
                    call = "self->" + self + "::" + memberName + "(" + arguments + ")";
                }
            }
            else if (method->getAccess() == clang::AS_protected && !request.freeOperator)
            {
                const std::string accessor = name + "_pa";
                aliases += "struct " + accessor + " : " + self + " { using " + self + "::" + memberName + "; };\n";
                const std::string member = "static_cast<" + resultAlias + " (" + convention + ownerType + "::*)(" +
                                           parameterTypes + ")" + (method->isConst() ? " const" : "") +
                                           (rvalueReceiver ? " &&" : "") + ">(&" + accessor + "::" + memberName + ")";
                call = rvalueReceiver ? "(static_cast<" + self + "&&>(*self).*" + member + ")(" + arguments + ")"
                                      : "(self->*" + member + ")(" + arguments + ")";
            }
            else
            {
                const std::string member = "static_cast<" + resultAlias + " (" + convention + ownerType + "::*)(" +
                                           parameterTypes + ")" + (method->isConst() ? " const" : "") +
                                           (rvalueReceiver ? " &&" : "") + ">(&" + self + "::" + memberName + ")";
                call = rvalueReceiver && !request.freeOperator
                           ? "(static_cast<" + self + "&&>(*self).*" + member + ")(" + arguments + ")"
                           : (request.freeOperator ? "(self.*" : "(self->*") + member + ")(" + arguments + ")";
            }
            std::string resultType = "void";
            std::string body = call + ";";
            // A class result is trivially copyable (the projection only maps those): its bytes are copied to the
            // caller's memory. / Un resultado de clase es trivialmente copiable: se copian sus bytes.
            // X2-05: a non-trivial record result is constructed at out (guaranteed elision). / Un resultado record no
            //     trivial se construye en out.
            if (request.factoryResult || (classResult && cppNonTrivialRecordValue(result)))
            {
                if (request.factoryResult)
                {
                    resultType = resultAlias + "*";
                }
                body = std::string(request.factoryResult ? "return " : "") +
                       "::new (static_cast<void*>(out), __nsc_cpp_result_place_t{}) " + resultAlias + "(" + call + ");";
                aliases = "#ifndef NSC_CPP_RESULT_PLACE_TAG\n#define NSC_CPP_RESULT_PLACE_TAG\n"
                          "struct __nsc_cpp_result_place_t {};\n"
                          "inline void* operator new(decltype(sizeof 0), void* p, __nsc_cpp_result_place_t) noexcept "
                          "{ return p; }\n#endif\n" +
                          aliases;
            }
            else if (classResult)
            {
                body = "auto&& r = " + call + "; __builtin_memcpy(out, &r, sizeof(r));";
            }
            else if (referenceResult)
            {
                resultType = alias("q", result.getNonReferenceType()) + "*";
                body = "return &" + call + ";";
            }
            else if (request.negated)
            {
                resultType = "bool";
                body = "return !(" + call + ");";
            }
            else if (!result->isVoidType())
            {
                resultType = resultAlias;
                body = "return " + call + ";";
            }
            snippets.emplace_back(requestIndex, aliases + "extern \"C\" inline " + resultType + " " + name + "(" +
                                                    parameters + ") { " + body + " }\n");
        }
        // EN: All adapters are compiled with one reparse of the source. If Clang rejects one, each is compiled
        //     alone, so an adapter Clang rejects is not emitted and does not hide the others.
        // ES: Todos los adaptadores se compilan con un solo reanalisis de la fuente. Si Clang rechaza uno, se
        //     compila cada uno por separado: el que Clang rechaza no se emite ni oculta a los demas.
        bool callbackFailed = false;
        // X2: the diagnostics of the last compilation, to find the adapters Clang rejected. / Los diagnosticos de
        //     la ultima compilacion, para hallar los adaptadores que Clang rechazo.
        std::vector<CppSessionDiagnostic> thunkDiagnostics;
        const auto compile = [&](std::span<const std::pair<std::size_t, std::string>> selected) -> bool
        {
            thunkDiagnostics.clear();
            // MM1: the NativeSharp struct mirrors the adapters may name. / Los espejos que pueden nombrar.
            std::string code = source_ + "\n" + nativeStructMirrorSource();
            std::set<std::string> names;
            std::unordered_map<std::string, const clang::CXXRecordDecl*> descriptorRecords;
            for (const auto& [index, snippet] : selected)
            {
                code += snippet;
                names.insert(requests[index].symbol);
                if (requests[index].exceptionDescriptor)
                {
                    descriptorRecords.emplace(requests[index].symbol, requests[index].record);
                }
            }
            detail::DiagnosticCollector collector(thunkDiagnostics);
            noteSnippetSiteLocked("thunks"); // AB0 S6 (T105)
            // AB0 V1: over the .pch of the probes when it is ready (runSourceProbeLocked).
            auto unit = runSourceProbeLocked(code, detail::buildClangInvocationArguments(options_), &collector,
                                             &thunkDiagnostics);
            if (!unit || unit->getDiagnostics().hasErrorOccurred())
            {
                return false;
            }
            auto& thunkContext = unit->getASTContext();
            llvm::LLVMContext llvmContext;
            std::set<const clang::VarDecl*> neededVariables;
            std::unique_ptr<llvm::Module> module;
            for (;;)
            {
                auto generator = clang::CreateLLVMCodeGen(
                    unit->getDiagnostics(), "nsc.cpp.thunk", unit->getVirtualFileSystemPtr(),
                    unit->getHeaderSearchOpts(), unit->getPreprocessorOpts(), unit->getCodeGenOpts(), llvmContext);
                if (!generator)
                {
                    return false;
                }
                generator->Initialize(thunkContext);
                // AB0 S4 (T098): the top-level functions and the functions of the top-level linkage specifications of
                //     the thunk unit, in unit order, from a CppVagueLinkageIndex of that unit (built once here and
                //     reused by the offer below); the selection is unchanged.
                CppVagueLinkageIndex thunkIndex;
                thunkIndex.refresh(thunkContext, 0);
                for (const auto& entry : thunkIndex.topLevelAndLinkageFunctions())
                {
                    if (!entry.insideLinkageSpecification)
                    {
                        // T19-006: the placement new of the constructor adapters. / El placement new de los
                        // adaptadores.
                        if (const auto* place = llvm::dyn_cast<clang::FunctionDecl>(entry.declaration);
                            place && place->isOverloadedOperator() && place->hasBody() && place->getNumParams() == 3 &&
                            // X2-05: also the result tag of the in-place return adapters. / Tambien la de retorno en
                            // sitio.
                            (place->getParamDecl(2)->getType().getAsString().find("__nsc_cpp_place_t") !=
                                 std::string::npos ||
                             place->getParamDecl(2)->getType().getAsString().find("__nsc_cpp_result_place_t") !=
                                 std::string::npos) &&
                            !generator->HandleTopLevelDecl(
                                clang::DeclGroupRef(const_cast<clang::FunctionDecl*>(place))))
                        {
                            return false;
                        }
                        continue;
                    }
                    const auto* function = llvm::dyn_cast<clang::FunctionDecl>(entry.declaration);
                    if (!function || !function->getIdentifier() || !names.contains(function->getName().str()) ||
                        !function->hasBody())
                    {
                        continue;
                    }
                    if (!generator->HandleTopLevelDecl(clang::DeclGroupRef(const_cast<clang::FunctionDecl*>(function))))
                    {
                        return false;
                    }
                    generator->GetAddrOfGlobal(clang::GlobalDecl(function), false);
                }
                // EN: X2-05. As T15-014 does for the inline definitions, the vague-linkage definitions an adapter may
                //     reach (a function template specialization such as `wrap<int>`, the members of a class template
                //     specialization, inline functions) are offered after the adapters: Clang defers them and emits
                //     only those the adapters reach, which Sema instantiated without this generator attached.
                // ES: X2-05. Como T15-014 con las definiciones inline, se ofrecen tras los adaptadores las definiciones
                //     de enlace vago que un adaptador puede alcanzar; Clang las difiere y emite solo las alcanzadas.
                thunkIndex.refresh(thunkContext, 0);
                if (!offerVagueLinkageDefinitions(*generator, thunkContext, nullptr, &thunkIndex))
                {
                    return false;
                }
                // Offer only the internal definitions reached by this module. Dynamic initializers of
                // unrelated headers must not run, and every generated module is its own C++ unit.
                for (const auto* declaration : thunkIndex.memberClosureVisitSequence())
                {
                    if (const auto* variable = llvm::dyn_cast<clang::VarDecl>(declaration);
                        variable && neededVariables.contains(variable) &&
                        !generator->HandleTopLevelDecl(clang::DeclGroupRef(const_cast<clang::VarDecl*>(variable))))
                    {
                        return false;
                    }
                }
                std::vector<std::pair<const clang::VarDecl*, std::string>> candidates;
                for (const auto* declaration : thunkIndex.memberClosureVisitSequence())
                {
                    const auto* variable = llvm::dyn_cast<clang::VarDecl>(declaration);
                    if (!variable || !variable->isThisDeclarationADefinition() || variable->isTemplated() ||
                        variable->getType()->isDependentType() || variable->isInvalidDecl() ||
                        variable->hasAttr<clang::DLLImportAttr>() || variable->isLocalVarDeclOrParm() ||
                        variable->isExternallyVisible() || neededVariables.contains(variable))
                    {
                        continue;
                    }
                    candidates.emplace_back(variable, generator->GetMangledName(clang::GlobalDecl(variable)).str());
                }
                generator->HandleTranslationUnit(thunkContext);
                module = generator->ReleaseModule();
                if (!module)
                {
                    return false;
                }
                bool added = false;
                for (const auto& [variable, mangled] : candidates)
                {
                    if (auto* global = module->getGlobalVariable(mangled, true);
                        global && global->isDeclaration() && !global->use_empty())
                    {
                        added |= neededVariables.insert(variable).second;
                    }
                }
                if (!added)
                {
                    break;
                }
                module.reset();
            }
            std::vector<std::string> defined;
            for (const auto& name : names)
            {
                auto* function = module->getFunction(name);
                if (!function || function->isDeclaration())
                {
                    continue;
                }
                if (const auto descriptor = descriptorRecords.find(name); descriptor != descriptorRecords.end())
                {
                    if (!heapMangler)
                    {
                        return false;
                    }
                    std::string mangled;
                    llvm::raw_string_ostream output(mangled);
                    heapMangler->mangleCXXRTTI(context.getCanonicalTagType(descriptor->second), output);
                    output.flush();
                    auto* global = module->getNamedGlobal(mangled);
                    if (!global || global->isDeclaration() || !function->use_empty())
                    {
                        return false;
                    }
                    function->eraseFromParent();
                    if (!llvm::GlobalAlias::create(llvm::Type::getInt8Ty(llvmContext), 0,
                                                   llvm::GlobalValue::WeakODRLinkage, name, global, module.get()))
                    {
                        return false;
                    }
                    defined.push_back(name);
                    continue;
                }
                function->setLinkage(llvm::GlobalValue::WeakODRLinkage);
                if (!function->hasComdat())
                {
                    function->setComdat(module->getOrInsertComdat(name));
                }
                defined.push_back(name);
            }
            if (defined.empty() || llvm::verifyModule(*module, &llvm::errs()))
            {
                return false;
            }
            if (onBitcodeChunk != nullptr)
            {
                std::vector<std::uint8_t> bitcode;
                serializeModuleToBitcode(*module, bitcode);
                module.reset();
                if (!(*onBitcodeChunk)(bitcode, defined, error))
                {
                    callbackFailed = true;
                    return false;
                }
            }
            else if (outIrModules != nullptr)
            {
                std::string ir;
                llvm::raw_string_ostream stream(ir);
                module->print(stream, nullptr);
                outIrModules->push_back(std::move(ir));
            }
            emitted.insert(emitted.end(), defined.begin(), defined.end());
            return true;
        };
        if (snippets.empty())
        {
            return true;
        }
        // EN: X2. When Clang rejects some adapters (a member of a specialization C++ never instantiates unless used,
        //     such as `reverse_iterator<list::iterator>::operator[]`), the rejected ones are found by the lines of
        //     their diagnostics (or of the notes that point back at them) and left out, and the rest compiled again;
        //     when the lines do not tell, the set is halved. Compiling each alone reparsed the header per adapter.
        // ES: X2. Si Clang rechaza algunos adaptadores, se hallan por las lineas de sus diagnosticos (o de las notas
        //     que los señalan) y se dejan fuera, y el resto se compila otra vez; si las lineas no lo dicen, el
        //     conjunto se divide a la mitad. Compilar cada uno aparte reanalizaba el encabezado por adaptador.
        const auto sourceLines = static_cast<unsigned>(std::count(source_.begin(), source_.end(), '\n')) + 1;
        const auto rejected = [&](std::span<const std::pair<std::size_t, std::string>> selected)
        {
            std::vector<std::pair<unsigned, unsigned>> ranges;
            unsigned line = sourceLines + 1;
            for (const auto& entry : selected)
            {
                const auto count = static_cast<unsigned>(std::count(entry.second.begin(), entry.second.end(), '\n'));
                ranges.emplace_back(line, line + std::max(count, 1u) - 1);
                line += count;
            }
            const auto mainFile = std::filesystem::path(inputPath_).filename();
            std::set<std::size_t> bad;
            std::function<void(const CppSessionDiagnostic&)> mark = [&](const CppSessionDiagnostic& diagnostic)
            {
                if (diagnostic.location && diagnostic.location->file.filename() == mainFile &&
                    diagnostic.location->line > sourceLines)
                {
                    for (std::size_t index = 0; index < ranges.size(); ++index)
                    {
                        if (diagnostic.location->line >= ranges[index].first &&
                            diagnostic.location->line <= ranges[index].second)
                        {
                            bad.insert(index);
                        }
                    }
                }
                for (const auto& note : diagnostic.notes)
                {
                    mark(note);
                }
            };
            // Only errors (with their notes) reject an adapter; a warning does not. / Solo los errores rechazan.
            for (const auto& diagnostic : thunkDiagnostics)
            {
                if (diagnostic.severity == CppSessionDiagnosticSeverity::Error ||
                    diagnostic.severity == CppSessionDiagnosticSeverity::Fatal)
                {
                    mark(diagnostic);
                }
            }
            return bad;
        };
        // Keep Clang's reason for a rejected type operation. Other sessions may still emit it;
        // the driver reports this only if the requested symbol remains undefined.
        const auto rememberGeneratedTypeFailure = [&](const std::pair<std::size_t, std::string>& entry)
        {
            const auto& request = requests[entry.first];
            if (!request.dynamicTarget && !request.exceptionDescriptor && !request.throwValue)
            {
                return;
            }
            std::vector<std::string> messages;
            std::function<void(const CppSessionDiagnostic&)> collect = [&](const CppSessionDiagnostic& diagnostic)
            {
                messages.push_back(describeCppDiagnostic(diagnostic));
                for (const auto& note : diagnostic.notes)
                {
                    collect(note);
                }
            };
            for (const auto& diagnostic : thunkDiagnostics)
            {
                if (diagnostic.severity == CppSessionDiagnosticSeverity::Error ||
                    diagnostic.severity == CppSessionDiagnosticSeverity::Fatal)
                {
                    collect(diagnostic);
                }
            }
            recordInstantiationFailureLocked(request.symbol, *request.record, std::move(messages),
                                             "Clang rejected the requested C++ type operation");
        };
        std::function<void(std::vector<std::pair<std::size_t, std::string>>)> halve =
            [&](std::vector<std::pair<std::size_t, std::string>> part)
        {
            if (callbackFailed || part.empty() || compile(part) || callbackFailed)
            {
                return;
            }
            if (part.size() == 1)
            {
                rememberGeneratedTypeFailure(part.front());
                return;
            }
            const auto middle = part.begin() + static_cast<std::ptrdiff_t>(part.size() / 2);
            halve({part.begin(), middle});
            if (!callbackFailed)
            {
                halve({middle, part.end()});
            }
        };
        const std::size_t chunkLimit = maxSymbolsPerChunk == 0 ? snippets.size() : maxSymbolsPerChunk;
        for (std::size_t chunkBegin = 0; chunkBegin < snippets.size() && !callbackFailed; chunkBegin += chunkLimit)
        {
            const std::size_t chunkEnd = std::min(snippets.size(), chunkBegin + chunkLimit);
            std::vector<std::pair<std::size_t, std::string>> current(
                snippets.begin() + static_cast<std::ptrdiff_t>(chunkBegin),
                snippets.begin() + static_cast<std::ptrdiff_t>(chunkEnd));
            bool chunkDone = false;
            for (int attempt = 0; attempt < 8 && !current.empty() && !callbackFailed; ++attempt)
            {
                if (compile(current))
                {
                    chunkDone = true;
                    break;
                }
                if (callbackFailed)
                {
                    chunkDone = true;
                    break;
                }
                if (current.size() == 1)
                {
                    rememberGeneratedTypeFailure(current.front());
                    chunkDone = true;
                    break;
                }
                const auto bad = rejected(current);
                if (bad.empty())
                {
                    halve(std::move(current));
                    chunkDone = true;
                    break;
                }
                std::vector<std::pair<std::size_t, std::string>> kept;
                for (std::size_t index = 0; index < current.size(); ++index)
                {
                    if (!bad.contains(index))
                    {
                        kept.push_back(std::move(current[index]));
                    }
                    else if (requests[current[index].first].dynamicTarget ||
                             requests[current[index].first].exceptionDescriptor ||
                             requests[current[index].first].throwValue)
                    {
                        std::vector<std::pair<std::size_t, std::string>> one{current[index]};
                        if (!compile(one) && !callbackFailed)
                        {
                            rememberGeneratedTypeFailure(one.front());
                        }
                    }
                }
                current = std::move(kept);
            }
            if (!chunkDone && !current.empty() && !callbackFailed)
            {
                halve(std::move(current));
            }
        }
        return !callbackFailed;
    }

    // X3-04: see CppInteropSession::emitCppInterfaceAdapterIR. / Ver CppInteropSession::emitCppInterfaceAdapterIR.
    std::optional<std::string> emitCppInterfaceAdapterIR(const CppInterfaceAdapterRequest& request,
                                                         std::string& error) const override
    {
        std::lock_guard lock(mutex_);
        llvm::LLVMContext llvmContext;
        auto module = emitCppInterfaceAdapterModuleLocked(request, error, llvmContext);
        if (!module)
        {
            return std::nullopt;
        }
        std::string ir;
        llvm::raw_string_ostream stream(ir);
        module->print(stream, nullptr);
        return ir;
    }

    std::optional<std::vector<std::uint8_t>> emitCppInterfaceAdapterBitcode(const CppInterfaceAdapterRequest& request,
                                                                            std::string& error) const override
    {
        std::lock_guard lock(mutex_);
        llvm::LLVMContext llvmContext;
        auto module = emitCppInterfaceAdapterModuleLocked(request, error, llvmContext);
        if (!module)
        {
            return std::nullopt;
        }
        std::vector<std::uint8_t> bitcode;
        serializeModuleToBitcode(*module, bitcode);
        return bitcode;
    }

    // AB0 V1 (C1): see CppInteropSession::emitCppInterfaceAdapterBatchBitcode. One object for every
    //     adapter of this session instead of one each.
    std::optional<std::vector<std::uint8_t>>
    emitCppInterfaceAdapterBatchBitcode(std::span<const CppInterfaceAdapterRequest> requests,
                                        std::string& error) const override
    {
        if (requests.empty())
        {
            error = "no interface adapter was requested";
            return std::nullopt;
        }
        std::lock_guard lock(mutex_);
        llvm::LLVMContext llvmContext;
        auto module = emitCppInterfaceAdapterBatchModuleLocked(requests, error, llvmContext);
        if (!module)
        {
            return std::nullopt;
        }
        std::vector<std::uint8_t> bitcode;
        serializeModuleToBitcode(*module, bitcode);
        return bitcode;
    }

    // AB0 V1 (C1): the text of one interface adapter, without the preamble of the unit and without source_,
    //     so that a single adapter and a whole batch of them are built by exactly this code. declarationsOut
    //     is the body of the `extern "C"` block the caller opens once for the whole unit; definitionOut is
    //     everything that follows it: the adapter struct, its constructor entries, its bind and its destroy.
    bool buildCppInterfaceAdapterTextLocked(const CppInterfaceAdapterRequest& request, std::string& declarationsOut,
                                            std::string& definitionOut, std::string& bindOut,
                                            std::set<std::string>& constructorEntriesOut, std::string& error) const
    {
        basic::PhaseCounters::add("cpp.interface-adapters.requests");
        basic::PhaseCounters::add("cpp.interface-adapters.methods", request.methods.size());
        if (!ast_ || !ast_->getASTContext().getLangOpts().CPlusPlus || options_.macroExpansionOnly)
        {
            error = "not a C++ session";
            return false;
        }
        auto& context = ast_->getASTContext();
        const clang::CXXRecordDecl* interface = nullptr;
        const auto lookupStarted = std::chrono::steady_clock::now();
        std::vector<const clang::DeclContext*> pending{context.getTranslationUnitDecl()};
        while (!pending.empty() && !interface)
        {
            const auto* scope = pending.back();
            pending.pop_back();
            for (const auto* declaration : scope->decls())
            {
                if (const auto* record = llvm::dyn_cast<clang::CXXRecordDecl>(declaration);
                    record && record->isThisDeclarationADefinition() && declarationUsr(record) == request.interfaceUsr)
                {
                    interface = record;
                    break;
                }
                if (llvm::isa<clang::NamespaceDecl>(declaration) || llvm::isa<clang::LinkageSpecDecl>(declaration) ||
                    llvm::isa<clang::CXXRecordDecl>(declaration))
                {
                    pending.push_back(llvm::cast<clang::DeclContext>(declaration));
                }
            }
        }
        basic::PhaseCounters::add("cpp.interface-adapters.lookup-us",
                                  static_cast<std::uint64_t>(std::chrono::duration_cast<std::chrono::microseconds>(
                                                                 std::chrono::steady_clock::now() - lookupStarted)
                                                                 .count()));
        if (!interface)
        {
            basic::PhaseCounters::add("cpp.interface-adapters.interface-not-declared");
            basic::DiagnosticTrace::write(basic::DiagnosticTrace::Channel::Adapter,
                                          "interface not declared here: " + request.interfaceUsr);
            error = "the interface is not declared in this translation unit";
            return false;
        }
        // The pure virtual methods of the interface and its bases, by name. / Los virtuales puros por nombre.
        std::multimap<std::string, const clang::CXXMethodDecl*> methods;
        std::vector<const clang::CXXRecordDecl*> records{interface};
        while (!records.empty())
        {
            const auto* record = records.back();
            records.pop_back();
            for (const auto* method : record->methods())
            {
                if (method->isVirtual() && !llvm::isa<clang::CXXDestructorDecl>(method) && method->getIdentifier())
                {
                    methods.emplace(method->getNameAsString(), method);
                }
            }
            for (const auto& base : record->bases())
            {
                if (const auto* baseRecord = base.getType()->getAsCXXRecordDecl())
                {
                    records.push_back(baseRecord);
                }
            }
        }
        clang::PrintingPolicy policy(context.getLangOpts());
        policy.FullyQualifiedName = true;
        policy.SuppressScope = false;
        const std::string interfaceName = "::" + interface->getQualifiedNameAsString();
        std::string declarations;
        std::string overrides;
        for (std::size_t index = 0; index < request.methods.size(); ++index)
        {
            const auto& [name, boundary] = request.methods[index];
            // X3-04: the overload whose parameter spellings the request gives. / La sobrecarga cuyas escrituras de
            //     parametros da la solicitud.
            const clang::CXXMethodDecl* method = nullptr;
            const auto [first, last] = methods.equal_range(name);
            for (auto candidate = first; candidate != last && !method; ++candidate)
            {
                if (index >= request.methodParameterSpellings.size())
                {
                    method = candidate->second;
                    break;
                }
                const auto& spellings = request.methodParameterSpellings[index];
                if (spellings.size() != candidate->second->getNumParams())
                {
                    continue;
                }
                bool same = true;
                for (unsigned parameter = 0; same && parameter < candidate->second->getNumParams(); ++parameter)
                {
                    same = describeType(candidate->second->getParamDecl(parameter)->getType(), context)
                               .unqualifiedCanonicalSpelling == spellings[parameter];
                }
                if (same)
                {
                    method = candidate->second;
                }
            }
            if (!method)
            {
                error = "the interface has no virtual method '" + name + "' with these parameters";
                return false;
            }
            const std::string result = method->getReturnType().getAsString(policy);
            const std::string callee = request.adapterName + "_m" + std::to_string(index);
            std::string parameters;
            std::string arguments;
            std::string types;
            for (unsigned parameter = 0; parameter < method->getNumParams(); ++parameter)
            {
                const std::string type = method->getParamDecl(parameter)->getType().getAsString(policy);
                parameters += (parameter ? ", " : "") + type + " a" + std::to_string(parameter);
                arguments += ", a" + std::to_string(parameter);
                types += ", " + type;
            }
            declarations += result + " " + callee + "(void*" + types + ") __asm__(\"" + boundary + "\");\n";
            overrides += "  " + result + " " + name + "(" + parameters + ")" + (method->isConst() ? " const" : "") +
                         " override { " + (method->getReturnType()->isVoidType() ? "" : "return ") + callee +
                         "(__nsc_self" + arguments + "); }\n";
        }
        // X3-01: an entry per public constructor of the base, `void* <adapter>_c<h>(void* storage, args...)`, named
        //     after the constructor's symbol: `base(args)` calls it with the ABI of that constructor. / Una entrada por
        //     constructor publico de la base, nombrada por su simbolo.
        std::string constructors;
        std::set<std::string> constructorEntries;
        {
            std::unique_ptr<clang::MangleContext> mangler(createSessionMangleContext(context));
            for (const auto* constructor : interface->ctors())
            {
                if (constructor->isDeleted() || constructor->getAccess() != clang::AS_public ||
                    constructor->isCopyOrMoveConstructor() || constructor->isVariadic())
                {
                    continue;
                }
                llvm::SmallString<128> symbol;
                llvm::raw_svector_ostream stream(symbol);
                mangler->mangleName(clang::GlobalDecl(constructor, clang::Ctor_Complete), stream);
                const std::string entry = cppInterfaceConstructSymbol(request.adapterName, symbol.str().str());
                std::string parameters;
                std::string arguments;
                for (unsigned parameter = 0; parameter < constructor->getNumParams(); ++parameter)
                {
                    parameters += ", " + constructor->getParamDecl(parameter)->getType().getAsString(policy) + " a" +
                                  std::to_string(parameter);
                    arguments += std::string(parameter ? ", " : "") + "static_cast<decltype(a" +
                                 std::to_string(parameter) + ")&&>(a" + std::to_string(parameter) + ")";
                }
                constructors += "extern \"C\" void* " + entry + "(void* storage" + parameters +
                                ") { return ::new "
                                "(storage, __nsc_iface_place_t{}) " +
                                request.adapterName + "(" + arguments + "); }\n";
                constructorEntries.insert(entry);
            }
        }
        const std::string bind = request.adapterName + "_bind";
        // A base without an accessible default constructor is built by `base(args)` only. / Una base sin constructor
        //     por defecto accesible solo la construye `base(args)`.
        bool defaultConstructible = false;
        if (ast_->hasSema())
        {
            if (auto* constructor =
                    postParseSema().LookupDefaultConstructor(const_cast<clang::CXXRecordDecl*>(interface)))
            {
                defaultConstructible = !constructor->isDeleted() && constructor->getAccess() == clang::AS_public;
            }
        }
        // EN: AO1. The adapter is a subobject of the NativeSharp object, at `storageOffset` inside it, so the
        //     address a C++ API holds is not the start of any allocation and the global `operator delete` must
        //     never see it. The adapter declares its OWN `operator delete`, which the deleting variant of the
        //     interface's virtual destructor calls instead: with that, nothing in the module refers to the
        //     global one, and a batch module of many adapters gives each its own.
        //     `__nsc_owned` is the ownership: null while C++ only borrows the object, and the address of the
        //     NativeSharp object once the program hands it over with `<adapter>_transfer`. A deletion with it
        //     null traps, exactly as before; with it set, the object is destroyed and its storage released by
        //     the compiler's own entry for that class, through `__nativesharp_release_object`.
        // ES: AO1. El adaptador es un subobjeto del objeto NativeSharp, en `storageOffset` dentro de el, asi
        //     que la direccion que tiene un API C++ no es el inicio de ninguna asignacion y el `operator
        //     delete` global no debe verla nunca. El adaptador declara el SUYO, que llama la variante de
        //     borrado del destructor virtual de la interfaz. `__nsc_owned` es la propiedad: nulo mientras C++
        //     solo tiene prestado el objeto, y la direccion del objeto NativeSharp cuando el programa lo
        //     entrega con `<adapter>_transfer`. Un borrado con el nulo atrapa, como antes; con el puesto, el
        //     objeto se destruye y su almacenamiento se libera con la entrada propia de esa clase.
        definitionOut =
            "extern \"C\" void " + request.adapterName +
            "_delete(void*);\n"
            "extern \"C\" void __nativesharp_release_object(void*);\n"
            "struct " +
            request.adapterName + " final : " + interfaceName + " {\n  using " + interfaceName +
            "::" + interface->getNameAsString() +
            ";\n  void* __nsc_self;\n  void* __nsc_owned = nullptr;\n"
            "  static void operator delete(void* p) { " +
            request.adapterName + "_delete(p); }\n" + overrides + "};\n" + constructors +
            // X3-01: constructed once, while its vtable pointer is still null (a new object is zeroed), by
            //     default when `base(args)` did not construct it. / Construido una vez, mientras su puntero de
            //     vtable sigue nulo, por defecto si `base(args)` no lo construyo.
            "extern \"C\" void* " + bind + "(void* storage, void* self) { if (!*static_cast<void**>(storage)) " +
            (defaultConstructible ? "::new (storage, __nsc_iface_place_t{}) " + request.adapterName + ";"
                                  : std::string("__builtin_trap();")) +
            " auto* a = static_cast<" + request.adapterName + "*>(storage); a->__nsc_self = self; return static_cast<" +
            interfaceName +
            "*>(a); }\n"
            // X3-01: destroyed with the NativeSharp object, when it was constructed. / Destruido con el objeto
            //     NativeSharp, si se construyo.
            "extern \"C\" void " +
            request.adapterName +
            "_destroy(void* object) { void* s = "
            "static_cast<char*>(object) + " +
            std::to_string(request.storageOffset) + "; if (*static_cast<void**>(s)) { static_cast<" +
            request.adapterName + "*>(s)->~" + request.adapterName +
            "(); *static_cast<void**>(s) = nullptr; } }\n"
            // AO1: the program hands the object over to C++, which from then on may delete it. Only an adapter
            //     that was constructed can carry the ownership; the storage of one that was not is zero.
            "extern \"C\" void " +
            request.adapterName +
            "_transfer(void* object) { void* s = "
            "static_cast<char*>(object) + " +
            std::to_string(request.storageOffset) + "; if (*static_cast<void**>(s)) static_cast<" +
            request.adapterName +
            "*>(s)->__nsc_owned = object; }\n"
            // AO1: what the adapter's `operator delete` calls, after the deleting destructor has already
            //     destroyed the adapter subobject. The vtable pointer is cleared first, so the destruction of
            //     the NativeSharp object skips the adapter instead of destroying it twice, and the ownership is
            //     cleared so a second deletion traps. `__nsc_owned` is a pointer with a trivial destructor and
            //     the subobject's storage is intact until this returns, which is what makes reading it here
            //     sound in practice.
            "extern \"C\" void " +
            request.adapterName + "_delete(void* p) { auto* a = static_cast<" + request.adapterName +
            "*>(p); void* owner = a->__nsc_owned; if (!owner) __builtin_trap(); "
            "a->__nsc_owned = nullptr; *static_cast<void**>(p) = nullptr; "
            "__nativesharp_release_object(owner); }\n";
        declarationsOut = declarations;
        bindOut = bind;
        constructorEntriesOut = constructorEntries;
        return true;
    }

    std::unique_ptr<llvm::Module> emitCppInterfaceAdapterModuleLocked(const CppInterfaceAdapterRequest& request,
                                                                      std::string& error,
                                                                      llvm::LLVMContext& llvmContext) const
    {
        // AB0 V1 (B3): one adapter, in three parts: finding the interface in this translation unit, parsing
        //     the adapter source, and generating its code. The whole emission was one opaque subphase before,
        //     so which of the three carried the time was unknown.
        const basic::DiagnosticTraceScope adapterScope(basic::DiagnosticTrace::Channel::Adapter,
                                                       "adapter " + request.adapterName);
        std::string declarations;
        std::string definition;
        std::string bind;
        std::set<std::string> constructorEntries;
        if (!buildCppInterfaceAdapterTextLocked(request, declarations, definition, bind, constructorEntries, error))
        {
            return nullptr;
        }
        // AB0 V1 (C2): the adapter unit is source_ plus the adapter, unless a .pch of this session already
        //     carries source_, in which case the text is left out and the .pch is given to Clang below. Five
        //     adapters in one project parsed source_ five times before this.
        const bool adapterOverPch = prepareSnippetPchLocked();
        const std::string code =
            (adapterOverPch ? std::string() : source_) +
            "\nstruct __nsc_iface_place_t {};\n"
            "inline void* operator new(decltype(sizeof(0)), void* p, __nsc_iface_place_t) noexcept "
            "{ return p; }\n"
            "extern \"C\" {\n" +
            declarations + "}\n" + definition;
        llvm::IntrusiveRefCntPtr<llvm::vfs::FileSystem> filesystem(llvm::vfs::createPhysicalFileSystem().release());
        if (filesystem->setCurrentWorkingDirectory(utf8(options_.workingDirectory)))
        {
            error = "no working directory";
            return nullptr;
        }
        std::vector<CppSessionDiagnostic> adapterDiagnostics;
        detail::DiagnosticCollector collector(adapterDiagnostics);
        // EN: Respect the session's RTTI setting and keep Clang's PCH validation enabled.
        // ES: Respetar el RTTI de la sesion y mantener activa la validacion del PCH de Clang.
        auto adapterArguments = detail::buildClangInvocationArguments(options_);
        // AB0 V1 (C2): when a .pch of this session covers source_, the adapter unit is compiled over it
        //     and `code` above already left the text of source_ out. Only one -include-pch may be given,
        //     so this is skipped when the options already carry one.
        if (adapterOverPch && !options_.precompiledHeaderPath)
        {
            adapterArguments.push_back("-include-pch");
            adapterArguments.push_back(utf8(*snippetPchLocked()));
            // A reused .pch must be refused when a header it read changed, system headers included. Clang
            //     checks user headers by default and system headers only with this cc1 option; the driver
            //     spelling of it is dropped when modules are off, so it is passed through -Xclang.
            adapterArguments.push_back("-Xclang");
            adapterArguments.push_back("-fmodules-validate-system-headers");
            filesystem = withSnippetPchInputLocked(std::move(filesystem));
        }
        basic::PhaseCounters::add(adapterOverPch ? "cpp.interface-adapters.used-pch"
                                                 : "cpp.interface-adapters.reparse-source");
        basic::PhaseCounters::add("cpp.interface-adapters.source-bytes", code.size());
        noteSnippetSiteLocked("interface-adapters"); // AB0 S6 (T106)
        std::unique_ptr<clang::ASTUnit> unit;
        {
            const basic::DiagnosticTraceScope parseScope(basic::DiagnosticTrace::Channel::Adapter,
                                                         "adapter-parse " + request.adapterName +
                                                             " bytes=" + std::to_string(code.size()) +
                                                             (adapterOverPch ? " over-pch" : " reparse-source"));
            const auto parseStarted = std::chrono::steady_clock::now();
            unit = detail::runClangSessionAction(code, adapterArguments, inputPath_, utf8(options_.driverReferencePath),
                                                 &collector, std::move(filesystem), CppCancellationToken{});
            basic::PhaseCounters::add("cpp.interface-adapters.parse-us",
                                      static_cast<std::uint64_t>(std::chrono::duration_cast<std::chrono::microseconds>(
                                                                     std::chrono::steady_clock::now() - parseStarted)
                                                                     .count()));
        }
        // AB0 V1 (C2): a .pch reused from an earlier run that Clang refuses is rebuilt and the unit parsed again.
        if ((!unit || unit->getDiagnostics().hasErrorOccurred()) && adapterOverPch && !options_.precompiledHeaderPath &&
            rebuildReusedSnippetPchLocked())
        {
            unit.reset();
            adapterDiagnostics.clear();
            llvm::IntrusiveRefCntPtr<llvm::vfs::FileSystem> retryFilesystem(
                llvm::vfs::createPhysicalFileSystem().release());
            if (retryFilesystem->setCurrentWorkingDirectory(utf8(options_.workingDirectory)))
            {
                error = "no working directory";
                return nullptr;
            }
            unit = detail::runClangSessionAction(code, adapterArguments, inputPath_, utf8(options_.driverReferencePath),
                                                 &collector, withSnippetPchInputLocked(std::move(retryFilesystem)),
                                                 CppCancellationToken{});
        }
        if (!unit || unit->getDiagnostics().hasErrorOccurred())
        {
            error = "Clang rejects the adapter";
            for (const auto& diagnostic : adapterDiagnostics)
            {
                if (diagnostic.severity == CppSessionDiagnosticSeverity::Error ||
                    diagnostic.severity == CppSessionDiagnosticSeverity::Fatal)
                {
                    error += ": " + describeCppDiagnostic(diagnostic);
                    break;
                }
            }
            return nullptr;
        }
        auto& adapterContext = unit->getASTContext();
        const basic::DiagnosticTraceScope codegenScope(basic::DiagnosticTrace::Channel::Adapter,
                                                       "adapter-codegen " + request.adapterName);
        const auto codegenStarted = std::chrono::steady_clock::now();
        auto generator = clang::CreateLLVMCodeGen(unit->getDiagnostics(), "nsc.cpp.interface",
                                                  unit->getVirtualFileSystemPtr(), unit->getHeaderSearchOpts(),
                                                  unit->getPreprocessorOpts(), unit->getCodeGenOpts(), llvmContext);
        if (!generator)
        {
            error = "Clang has no code generator";
            return nullptr;
        }
        generator->Initialize(adapterContext);
        // AB0 S4 (T098): as the thunk unit, the functions in unit order from an index of the adapter unit.
        CppVagueLinkageIndex adapterIndex;
        adapterIndex.refresh(adapterContext, 0);
        for (const auto& entry : adapterIndex.topLevelAndLinkageFunctions())
        {
            if (!entry.insideLinkageSpecification)
            {
                if (const auto* place = llvm::dyn_cast<clang::FunctionDecl>(entry.declaration);
                    place && place->isOverloadedOperator() && place->hasBody() && place->getNumParams() == 3 &&
                    place->getParamDecl(2)->getType().getAsString().find("__nsc_iface_place_t") != std::string::npos)
                {
                    generator->HandleTopLevelDecl(clang::DeclGroupRef(const_cast<clang::FunctionDecl*>(place)));
                }
                continue;
            }
            if (const auto* function = llvm::dyn_cast<clang::FunctionDecl>(entry.declaration);
                function && function->getIdentifier() && function->hasBody() &&
                (function->getName() == bind || function->getName() == request.adapterName + "_destroy" ||
                 function->getName() == request.adapterName + "_transfer" ||
                 function->getName() == request.adapterName + "_delete" ||
                 constructorEntries.contains(function->getName().str())))
            {
                generator->HandleTopLevelDecl(clang::DeclGroupRef(const_cast<clang::FunctionDecl*>(function)));
                generator->GetAddrOfGlobal(clang::GlobalDecl(function), false);
            }
        }
        // EN: EK1. The inline definitions the adapter reaches, as for a member adapter (X2-05): the destructor of a
        //     base defined `inline` outside its class is emitted with the adapter whose destructor calls it.
        adapterIndex.refresh(adapterContext, 0);
        if (!offerVagueLinkageDefinitions(*generator, adapterContext, nullptr, &adapterIndex))
        {
            error = "Clang rejects an inline definition the adapter reaches";
            return nullptr;
        }
        generator->HandleTranslationUnit(adapterContext);
        auto module = generator->ReleaseModule();
        basic::PhaseCounters::add("cpp.interface-adapters.codegen-us",
                                  static_cast<std::uint64_t>(std::chrono::duration_cast<std::chrono::microseconds>(
                                                                 std::chrono::steady_clock::now() - codegenStarted)
                                                                 .count()));
        if (!module)
        {
            error = "Clang emitted no module";
            return nullptr;
        }
        std::vector<std::string> exported(constructorEntries.begin(), constructorEntries.end());
        exported.push_back(request.adapterName + "_destroy");
        exported.push_back(request.adapterName + "_transfer"); // AO1
        exported.push_back(request.adapterName + "_delete");   // AO1
        for (const auto& name : exported)
        {
            if (auto* entry = module->getFunction(name); entry && !entry->isDeclaration())
            {
                entry->setLinkage(llvm::GlobalValue::WeakODRLinkage);
                if (!entry->hasComdat())
                {
                    entry->setComdat(module->getOrInsertComdat(entry->getName()));
                }
            }
        }
        auto* function = module->getFunction(bind);
        if (!function || function->isDeclaration())
        {
            error = "Clang did not emit the bind function";
            return nullptr;
        }
        function->setLinkage(llvm::GlobalValue::WeakODRLinkage);
        if (!function->hasComdat())
        {
            function->setComdat(module->getOrInsertComdat(bind));
        }
        // The vtables of the abstract bases, which the adapter's constructor installs for an instant, point at the C
        // runtime's `_purecall`; a private trap stands for it. / Las vtables de las bases abstractas apuntan al
        // `_purecall` del runtime de C; lo sustituye una trampa privada.
        // AO1: the same for the GLOBAL `operator delete`, which is now a net rather than the path: every adapter
        // declares its own `operator delete`, which the deleting variant of the interface's virtual destructor
        // calls, and that one honours the deletion when the program handed the object over and traps when it did
        // not. A reference to the global one would mean a path that bypassed it, and it must not free a pointer
        // into the middle of a NativeSharp object. / Lo mismo para el `operator delete` GLOBAL, que ahora es una
        // red y no el camino: cada adaptador declara el suyo.
        std::vector<llvm::Function*> runtime;
        for (auto& candidate : *module)
        {
            if (candidate.isDeclaration() &&
                (candidate.getName() == "_purecall" || candidate.getName().starts_with("??3@")))
            {
                runtime.push_back(&candidate);
            }
        }
        for (std::size_t index = 0; index < runtime.size(); ++index)
        {
            auto* replaced = runtime[index];
            auto* trap = llvm::Function::Create(replaced->getFunctionType(), llvm::GlobalValue::InternalLinkage,
                                                request.adapterName + "_trap" + std::to_string(index), module.get());
            llvm::IRBuilder<> builder(llvm::BasicBlock::Create(module->getContext(), "entry", trap));
            builder.CreateIntrinsic(builder.getVoidTy(), llvm::Intrinsic::trap, llvm::ArrayRef<llvm::Value*>{});
            builder.CreateUnreachable();
            replaced->replaceAllUsesWith(trap);
            replaced->eraseFromParent();
        }
        if (llvm::verifyModule(*module, &llvm::errs()))
        {
            error = "the adapter module is invalid";
            return nullptr;
        }
        return module;
    } // AB0 V1 (C1): every interface adapter of this session in one translation unit. One Clang action instead

    //     of one per class: the unit is parsed once, the placement-new operator is declared once, and the
    //     inline definitions the adapters reach are offered once.
    std::unique_ptr<llvm::Module>
    emitCppInterfaceAdapterBatchModuleLocked(std::span<const CppInterfaceAdapterRequest> requests, std::string& error,
                                             llvm::LLVMContext& llvmContext) const
    {
        const basic::DiagnosticTraceScope adapterScope(
            basic::DiagnosticTrace::Channel::Adapter, "adapter-batch " + std::to_string(requests.size()) + " adapters");
        basic::PhaseCounters::add("cpp.interface-adapters.batches");
        basic::PhaseCounters::add("cpp.interface-adapters.batched", requests.size());
        std::string declarations;
        std::string definitions;
        std::vector<std::string> binds;
        std::vector<std::string> exported;
        std::set<std::string> wanted;
        for (const CppInterfaceAdapterRequest& request : requests)
        {
            std::string adapterDeclarations;
            std::string adapterDefinition;
            std::string bind;
            std::set<std::string> constructorEntries;
            if (!buildCppInterfaceAdapterTextLocked(request, adapterDeclarations, adapterDefinition, bind,
                                                    constructorEntries, error))
            {
                return nullptr;
            }
            declarations += adapterDeclarations;
            definitions += adapterDefinition;
            binds.push_back(bind);
            wanted.insert(bind);
            wanted.insert(request.adapterName + "_destroy");
            exported.push_back(request.adapterName + "_destroy");
            wanted.insert(request.adapterName + "_transfer"); // AO1
            exported.push_back(request.adapterName + "_transfer");
            wanted.insert(request.adapterName + "_delete");
            exported.push_back(request.adapterName + "_delete");
            for (const std::string& entry : constructorEntries)
            {
                wanted.insert(entry);
                exported.push_back(entry);
            }
        }
        const bool adapterOverPch = prepareSnippetPchLocked();
        const std::string code =
            (adapterOverPch ? std::string() : source_) +
            "\nstruct __nsc_iface_place_t {};\n"
            "inline void* operator new(decltype(sizeof(0)), void* p, __nsc_iface_place_t) noexcept "
            "{ return p; }\n"
            "extern \"C\" {\n" +
            declarations + "}\n" + definitions;
        llvm::IntrusiveRefCntPtr<llvm::vfs::FileSystem> filesystem(llvm::vfs::createPhysicalFileSystem().release());
        if (filesystem->setCurrentWorkingDirectory(utf8(options_.workingDirectory)))
        {
            error = "no working directory";
            return nullptr;
        }
        std::vector<CppSessionDiagnostic> adapterDiagnostics;
        detail::DiagnosticCollector collector(adapterDiagnostics);
        // EN: Respect the session's RTTI setting and keep Clang's PCH validation enabled.
        // ES: Respetar el RTTI de la sesion y mantener activa la validacion del PCH de Clang.
        auto adapterArguments = detail::buildClangInvocationArguments(options_);
        // AB0 V1 (C2): when a .pch of this session covers source_, the adapter unit is compiled over it
        //     and `code` above already left the text of source_ out. Only one -include-pch may be given,
        //     so this is skipped when the options already carry one.
        if (adapterOverPch && !options_.precompiledHeaderPath)
        {
            adapterArguments.push_back("-include-pch");
            adapterArguments.push_back(utf8(*snippetPchLocked()));
            // A reused .pch must be refused when a header it read changed, system headers included. Clang
            //     checks user headers by default and system headers only with this cc1 option; the driver
            //     spelling of it is dropped when modules are off, so it is passed through -Xclang.
            adapterArguments.push_back("-Xclang");
            adapterArguments.push_back("-fmodules-validate-system-headers");
            filesystem = withSnippetPchInputLocked(std::move(filesystem));
        }
        basic::PhaseCounters::add(adapterOverPch ? "cpp.interface-adapters.used-pch"
                                                 : "cpp.interface-adapters.reparse-source");
        basic::PhaseCounters::add("cpp.interface-adapters.source-bytes", code.size());
        noteSnippetSiteLocked("interface-adapters"); // AB0 S6 (T106)
        std::unique_ptr<clang::ASTUnit> unit;
        {
            const basic::DiagnosticTraceScope parseScope(basic::DiagnosticTrace::Channel::Adapter,
                                                         "adapter-batch-parse " + std::to_string(requests.size()) +
                                                             " adapters bytes=" + std::to_string(code.size()) +
                                                             (adapterOverPch ? " over-pch" : " reparse-source"));
            const auto parseStarted = std::chrono::steady_clock::now();
            unit = detail::runClangSessionAction(code, adapterArguments, inputPath_, utf8(options_.driverReferencePath),
                                                 &collector, std::move(filesystem), CppCancellationToken{});
            basic::PhaseCounters::add("cpp.interface-adapters.parse-us",
                                      static_cast<std::uint64_t>(std::chrono::duration_cast<std::chrono::microseconds>(
                                                                     std::chrono::steady_clock::now() - parseStarted)
                                                                     .count()));
        }
        // AB0 V1 (C2): a .pch reused from an earlier run that Clang refuses is rebuilt and the unit parsed again.
        if ((!unit || unit->getDiagnostics().hasErrorOccurred()) && adapterOverPch && !options_.precompiledHeaderPath &&
            rebuildReusedSnippetPchLocked())
        {
            unit.reset();
            adapterDiagnostics.clear();
            llvm::IntrusiveRefCntPtr<llvm::vfs::FileSystem> retryFilesystem(
                llvm::vfs::createPhysicalFileSystem().release());
            if (retryFilesystem->setCurrentWorkingDirectory(utf8(options_.workingDirectory)))
            {
                error = "no working directory";
                return nullptr;
            }
            unit = detail::runClangSessionAction(code, adapterArguments, inputPath_, utf8(options_.driverReferencePath),
                                                 &collector, withSnippetPchInputLocked(std::move(retryFilesystem)),
                                                 CppCancellationToken{});
        }
        if (!unit || unit->getDiagnostics().hasErrorOccurred())
        {
            error = "Clang rejects the batch of adapters";
            for (const auto& diagnostic : adapterDiagnostics)
            {
                if (diagnostic.severity == CppSessionDiagnosticSeverity::Error ||
                    diagnostic.severity == CppSessionDiagnosticSeverity::Fatal)
                {
                    error += ": " + describeCppDiagnostic(diagnostic);
                    break;
                }
            }
            return nullptr;
        }
        auto& adapterContext = unit->getASTContext();
        const basic::DiagnosticTraceScope codegenScope(basic::DiagnosticTrace::Channel::Adapter,
                                                       "adapter-batch-codegen " + std::to_string(requests.size()) +
                                                           " adapters");
        const auto codegenStarted = std::chrono::steady_clock::now();
        auto generator = clang::CreateLLVMCodeGen(unit->getDiagnostics(), "nsc.cpp.interface",
                                                  unit->getVirtualFileSystemPtr(), unit->getHeaderSearchOpts(),
                                                  unit->getPreprocessorOpts(), unit->getCodeGenOpts(), llvmContext);
        if (!generator)
        {
            error = "Clang has no code generator";
            return nullptr;
        }
        generator->Initialize(adapterContext);
        // AB0 S4 (T098): as the thunk unit, the functions in unit order from an index of the adapter unit.
        CppVagueLinkageIndex adapterIndex;
        adapterIndex.refresh(adapterContext, 0);
        for (const auto& entry : adapterIndex.topLevelAndLinkageFunctions())
        {
            if (!entry.insideLinkageSpecification)
            {
                if (const auto* place = llvm::dyn_cast<clang::FunctionDecl>(entry.declaration);
                    place && place->isOverloadedOperator() && place->hasBody() && place->getNumParams() == 3 &&
                    place->getParamDecl(2)->getType().getAsString().find("__nsc_iface_place_t") != std::string::npos)
                {
                    generator->HandleTopLevelDecl(clang::DeclGroupRef(const_cast<clang::FunctionDecl*>(place)));
                }
                continue;
            }
            if (const auto* function = llvm::dyn_cast<clang::FunctionDecl>(entry.declaration);
                function && function->getIdentifier() && function->hasBody() &&
                wanted.contains(function->getName().str()))
            {
                generator->HandleTopLevelDecl(clang::DeclGroupRef(const_cast<clang::FunctionDecl*>(function)));
                generator->GetAddrOfGlobal(clang::GlobalDecl(function), false);
            }
        }
        // EN: EK1. The inline definitions the adapter reaches, as for a member adapter (X2-05): the destructor of a
        //     base defined `inline` outside its class is emitted with the adapter whose destructor calls it.
        adapterIndex.refresh(adapterContext, 0);
        if (!offerVagueLinkageDefinitions(*generator, adapterContext, nullptr, &adapterIndex))
        {
            error = "Clang rejects an inline definition the adapter reaches";
            return nullptr;
        }
        generator->HandleTranslationUnit(adapterContext);
        auto module = generator->ReleaseModule();
        basic::PhaseCounters::add("cpp.interface-adapters.codegen-us",
                                  static_cast<std::uint64_t>(std::chrono::duration_cast<std::chrono::microseconds>(
                                                                 std::chrono::steady_clock::now() - codegenStarted)
                                                                 .count()));
        if (!module)
        {
            error = "Clang emitted no module";
            return nullptr;
        }
        for (const auto& name : exported)
        {
            if (auto* entry = module->getFunction(name); entry && !entry->isDeclaration())
            {
                entry->setLinkage(llvm::GlobalValue::WeakODRLinkage);
                if (!entry->hasComdat())
                {
                    entry->setComdat(module->getOrInsertComdat(entry->getName()));
                }
            }
        }
        // AB0 V1 (C1): every adapter of the batch must have produced its bind function, or a class would
        //     be left without the symbol that binds it and the failure would only appear at link time.
        for (const std::string& name : binds)
        {
            auto* function = module->getFunction(name);
            if (!function || function->isDeclaration())
            {
                error = "Clang did not emit the bind function of " + name;
                return nullptr;
            }
            function->setLinkage(llvm::GlobalValue::WeakODRLinkage);
            if (!function->hasComdat())
            {
                function->setComdat(module->getOrInsertComdat(name));
            }
        }
        // The vtables of the abstract bases, which the adapter's constructor installs for an instant, point at the C
        // runtime's `_purecall`; a private trap stands for it. / Las vtables de las bases abstractas apuntan al
        // `_purecall` del runtime de C; lo sustituye una trampa privada.
        // AO1: the same for the GLOBAL `operator delete`, which is now a net rather than the path: every adapter
        // declares its own `operator delete`, which the deleting variant of the interface's virtual destructor
        // calls, and that one honours the deletion when the program handed the object over and traps when it did
        // not. A reference to the global one would mean a path that bypassed it, and it must not free a pointer
        // into the middle of a NativeSharp object. / Lo mismo para el `operator delete` GLOBAL, que ahora es una
        // red y no el camino: cada adaptador declara el suyo.
        std::vector<llvm::Function*> runtime;
        for (auto& candidate : *module)
        {
            if (candidate.isDeclaration() &&
                (candidate.getName() == "_purecall" || candidate.getName().starts_with("??3@")))
            {
                runtime.push_back(&candidate);
            }
        }
        for (std::size_t index = 0; index < runtime.size(); ++index)
        {
            auto* replaced = runtime[index];
            auto* trap = llvm::Function::Create(replaced->getFunctionType(), llvm::GlobalValue::InternalLinkage,
                                                requests.front().adapterName + "_batch_trap" + std::to_string(index),
                                                module.get());
            llvm::IRBuilder<> builder(llvm::BasicBlock::Create(module->getContext(), "entry", trap));
            builder.CreateIntrinsic(builder.getVoidTy(), llvm::Intrinsic::trap, llvm::ArrayRef<llvm::Value*>{});
            builder.CreateUnreachable();
            replaced->replaceAllUsesWith(trap);
            replaced->eraseFromParent();
        }
        if (llvm::verifyModule(*module, &llvm::errs()))
        {
            error = "the batched adapter module is invalid";
            return nullptr;
        }
        return module;
    }

    // EN: T13-006. The class and function templates declared at namespace scope, by their qualified C++ names,
    //     also through inline namespaces. NativeSharp writes a specialization of one of them by that name.
    // ES: T13-006. Las plantillas de clase y de funcion declaradas en un namespace, por sus nombres C++
    //     calificados, tambien a traves de namespaces inline. NativeSharp escribe una especializacion con ese nombre.
    bool functionTemplateHasUnboundPack(std::string_view qualifiedName, std::size_t explicitCount) const override
    {
        std::lock_guard lock(mutex_);
        if (!ast_ || !ast_->getASTContext().getLangOpts().CPlusPlus || options_.macroExpansionOnly)
        {
            return false;
        }
        ensureTemplatesByNameLocked();
        const auto found = cache_.templatesByQualifiedName.find(qualifiedName);
        if (found == cache_.templatesByQualifiedName.end())
        {
            return false;
        }
        for (const auto& [declaration, isFunction] : found->second)
        {
            if (!isFunction)
            {
                continue;
            }
            const auto* parameters = declaration->getTemplateParameters();
            if (!parameters)
            {
                continue;
            }
            // L-098: Defer partial explicit template arguments whenever remaining parameters must be deduced
            //     from call arguments (either required non-defaulted parameters like
            //     `std::chrono::duration_cast<To>(d)` or a trailing parameter pack like
            //     `std::make_unique<T>(args...)`).
            if (explicitCount < parameters->getMinRequiredArguments())
            {
                return true;
            }
            for (unsigned index = 0; index < parameters->size(); ++index)
            {
                if (parameters->getParam(index)->isParameterPack() && index >= explicitCount)
                {
                    return true;
                }
            }
        }
        return false;
    }

    bool hasVariableTemplates() const override
    {
        std::lock_guard lock(mutex_);
        if (!ast_ || !ast_->getASTContext().getLangOpts().CPlusPlus || options_.macroExpansionOnly)
        {
            return false;
        }
        std::vector<const clang::DeclContext*> pending{ast_->getASTContext().getTranslationUnitDecl()};
        for (std::size_t index = 0; index < pending.size() && index < 4096; ++index)
        {
            for (const auto* declaration : pending[index]->decls())
            {
                if (llvm::isa<clang::VarTemplateDecl>(declaration))
                {
                    return true;
                }
                if (const auto* ns = llvm::dyn_cast<clang::NamespaceDecl>(declaration))
                {
                    pending.push_back(ns);
                }
                else if (const auto* linkage = llvm::dyn_cast<clang::LinkageSpecDecl>(declaration))
                {
                    pending.push_back(linkage);
                }
            }
        }
        return false;
    }

    std::vector<CppNativeStructLayout> nativeStructLayoutsSnapshot() const override // MM1
    {
        std::lock_guard lock(mutex_);
        return nativeStructLayouts_;
    }

    std::optional<std::string> cppExceptionTypeDescriptor(std::string_view usr) const override
    {
        std::lock_guard lock(mutex_);
        if (!ast_ || usr.empty() || options_.macroExpansionOnly)
        {
            return std::nullopt;
        }
        auto& context = ast_->getASTContext();
        if (!context.getLangOpts().CPlusPlus || !context.getTargetInfo().getCXXABI().isMicrosoft())
        {
            return std::nullopt;
        }
        const auto* tag = findTagByUsrLocked(usr);
        const auto* record = tag ? llvm::dyn_cast<clang::CXXRecordDecl>(tag) : nullptr;
        if (!record || !record->getDefinition())
        {
            return std::nullopt;
        }
        auto mangler = createSessionMangleContext(context);
        if (!mangler)
        {
            return std::nullopt;
        }
        std::string symbol;
        llvm::raw_string_ostream stream(symbol);
        mangler->mangleCXXRTTI(context.getCanonicalTagType(record), stream);
        stream.flush();
        return symbol.empty() ? std::nullopt : std::make_optional(std::move(symbol));
    }

    // AB0 IA1: answered from the live AST, with the same USR index `recordHasMemberTemplates` uses. No parse.
    std::optional<bool> declaresRecordUsr(std::string_view usr) const override
    {
        std::lock_guard lock(mutex_);
        if (!ast_ || options_.macroExpansionOnly)
        {
            return std::nullopt;
        }
        return findTagByUsrLocked(usr) != nullptr;
    }

    bool recordHasMemberTemplates(std::string_view usr) const override
    {
        std::lock_guard lock(mutex_);
        if (!ast_ || !ast_->getASTContext().getLangOpts().CPlusPlus || options_.macroExpansionOnly)
        {
            return false;
        }
        const auto* tag = findTagByUsrLocked(usr);
        const auto* record = tag ? llvm::dyn_cast<clang::CXXRecordDecl>(tag) : nullptr;
        std::vector<const clang::CXXRecordDecl*> pending;
        if (record && record->getDefinition())
        {
            pending.push_back(record->getDefinition());
        }
        for (std::size_t index = 0; index < pending.size() && index < 64; ++index)
        {
            for (const auto* member : pending[index]->decls())
            {
                if (llvm::isa<clang::FunctionTemplateDecl>(member))
                {
                    return true;
                }
            }
            for (const auto& base : pending[index]->bases())
            {
                if (const auto* baseRecord = base.getType()->getAsCXXRecordDecl();
                    baseRecord && baseRecord->getDefinition())
                {
                    pending.push_back(baseRecord->getDefinition());
                }
            }
        }
        return false;
    }

    std::vector<std::string> memberTemplateNames() const override
    {
        std::lock_guard lock(mutex_);
        std::set<std::string> names;
        if (!ast_ || !ast_->getASTContext().getLangOpts().CPlusPlus || options_.macroExpansionOnly)
        {
            return {};
        }
        std::function<void(const clang::DeclContext&, unsigned)> visit =
            [&](const clang::DeclContext& scope, unsigned depth)
        {
            if (depth > 32)
            {
                return;
            }
            for (const auto* declaration : scope.decls())
            {
                if (const auto* functionTemplate = llvm::dyn_cast<clang::FunctionTemplateDecl>(declaration);
                    functionTemplate && llvm::isa<clang::CXXMethodDecl>(functionTemplate->getTemplatedDecl()) &&
                    functionTemplate->getDeclName().isIdentifier())
                {
                    names.insert(functionTemplate->getNameAsString());
                }
                else if (const auto* context = llvm::dyn_cast<clang::DeclContext>(declaration);
                         context && (llvm::isa<clang::NamespaceDecl>(declaration) ||
                                     llvm::isa<clang::CXXRecordDecl>(declaration) ||
                                     llvm::isa<clang::LinkageSpecDecl>(declaration)))
                {
                    visit(*context, depth + 1);
                }
            }
        };
        visit(*ast_->getASTContext().getTranslationUnitDecl(), 0);
        return {names.begin(), names.end()};
    }

    std::vector<CppTemplateName> templatesSnapshot() const override
    {
        std::lock_guard lock(mutex_);
        // T19-003: a macro expansion session reports only its macros. / Solo sus macros.
        if (!ast_ || !ast_->getASTContext().getLangOpts().CPlusPlus || options_.macroExpansionOnly)
        {
            return {};
        }
        if (cache_.templates)
        {
            return *cache_.templates;
        }
        std::vector<CppTemplateName> result;
        std::set<std::pair<std::string, bool>> seen;
        visitNamespaceTemplates(
            [&](const clang::TemplateDecl& declaration, bool function)
            {
                for (auto& name : allTemplateNames(declaration))
                {
                    if (seen.emplace(name, function).second)
                    {
                        result.push_back({std::move(name), function});
                    }
                }
            });
        cache_.templates = result;
        return result;
    }

    // EN: T13-006, T13-016, T13-017, T13-005, T13-014. Sema instantiates the template with the arguments that
    //     NativeSharp wrote, as a C++ translation unit naming the specialization at the end of the header would:
    //     Clang converts the arguments, selects a partial or explicit specialization, checks constraints and
    //     completes the record, or deduces the remaining arguments of a function template, packs included, and
    //     instantiates its definition. A rejection carries the diagnostics of Clang.
    // ES: T13-006, T13-016, T13-017, T13-005, T13-014. Sema instancia la plantilla con los argumentos que
    //     escribio NativeSharp, como lo haria una unidad C++ que nombra la especializacion al final del
    //     encabezado: Clang convierte los argumentos, elige una especializacion parcial o explicita, comprueba
    //     las restricciones y completa el record, o deduce los argumentos restantes de una plantilla de funcion,
    //     paquetes incluidos, e instancia su definicion. Un rechazo lleva los diagnosticos de Clang.
    std::optional<CppTemplateInstantiation>
    instantiateTemplate(std::string_view qualifiedName, bool function,
                        std::span<const CppTemplateArgument> arguments) const override
    {
        std::lock_guard lock(mutex_);
        lastMutation_ = {};
        auto result = instantiateTemplateLocked(qualifiedName, function, arguments);
        // T19-003: repeated after a reparse that adds a C++ macro wrapper. / Se repite tras un nuevo analisis que
        //     agrega un envoltorio de macro C++.
        if (result && result->instantiated)
        {
            templateUses_.push_back({std::string(qualifiedName), function, {arguments.begin(), arguments.end()}});
        }
        return result;
    }

    // L-096: Instantiate `std::shared_ptr<ClassMirror>` and declare
    // `__nsc_rt::__make_shared_class__t<hash>(ClassMirror*)`
    //     so NativeSharp can wrap a freshly constructed NativeSharp class instance in a real `std::shared_ptr`
    //     whose deleter invokes `__nsc_destroy_class_object`.
    std::optional<CppTemplateInstantiation> instantiateMakeSharedClass(const CppNativeStruct& structure) const override
    {
        std::lock_guard lock(mutex_);
        lastMutation_ = {};
        auto result = instantiateMakeSharedClassLocked(structure);
        if (result && result->instantiated)
        {
            makeSharedClassStructures_.push_back(structure);
        }
        return result;
    }

    // EN: L-111. The live translation unit also declares `std::default_delete<ClassMirror>` (L-096 prints it only in
    //     the source of reparses and adapters): when a later Sema action performs the pending instantiations (a
    //     function template deduced after `std::unordered_map<std::string, std::unique_ptr<NsClass>>` was named),
    //     `~unique_ptr` uses this specialization, not the primary template that needs a complete type. The
    //     declaration is built in the AST, with no reparse; its call operator has no body here, as the adapters'
    //     source defines it.
    // ES: L-111. La unidad viva tambien declara `std::default_delete<EspejoClase>` (L-096 solo la escribe en la
    //     fuente de reanalisis y adaptadores): cuando una accion posterior de Sema realiza las instanciaciones
    //     pendientes, `~unique_ptr` usa esta especializacion y no la plantilla primaria. Se construye en el AST, sin
    //     reanalisis; su operador de llamada no tiene cuerpo aqui, pues la fuente de los adaptadores lo define.
    void declareClassMirrorDeleterLocked(clang::CXXRecordDecl* mirror) const
    {
        if (!ast_ || !ast_->hasSema() || !ast_->getASTContext().getLangOpts().CPlusPlus)
        {
            return;
        }
        auto& context = ast_->getASTContext();
        ensureTemplatesByNameLocked();
        clang::ClassTemplateDecl* deleter = nullptr;
        if (const auto found = cache_.templatesByQualifiedName.find("std::default_delete");
            found != cache_.templatesByQualifiedName.end())
        {
            for (const auto& [declaration, isFunction] : found->second)
            {
                if (!isFunction)
                {
                    if ((deleter =
                             llvm::dyn_cast<clang::ClassTemplateDecl>(const_cast<clang::TemplateDecl*>(declaration))))
                    {
                        break;
                    }
                }
            }
        }
        if (!deleter)
        {
            return; // <memory> is not included: no unique_ptr can name the mirror.
        }
        const clang::QualType mirrorType = context.getCanonicalTagType(mirror);
        const clang::TemplateArgument argument(mirrorType);
        void* insertPosition = nullptr;
        if (deleter->findSpecialization(llvm::ArrayRef(argument), insertPosition))
        {
            return;
        }
        const auto& sources = context.getSourceManager();
        const auto location = sources.getLocForEndOfFile(sources.getMainFileID());
        auto* specialization = clang::ClassTemplateSpecializationDecl::Create(
            context, clang::TagTypeKind::Struct, deleter->getDeclContext(), location, location, deleter,
            llvm::ArrayRef(argument), false, nullptr);
        specialization->setSpecializationKind(clang::TSK_ExplicitSpecialization);
        specialization->setLexicalDeclContext(context.getTranslationUnitDecl());
        specialization->startDefinition();
        clang::FunctionProtoType::ExtProtoInfo prototype;
        prototype.TypeQuals.addConst();
        prototype.ExceptionSpec.Type = clang::EST_BasicNoexcept;
        const clang::QualType pointer = context.getPointerType(mirrorType);
        const clang::QualType parameters[] = {pointer};
        const clang::QualType callType = context.getFunctionType(context.VoidTy, parameters, prototype);
        auto* call = clang::CXXMethodDecl::Create(
            context, specialization, location,
            clang::DeclarationNameInfo(context.DeclarationNames.getCXXOperatorName(clang::OO_Call), location), callType,
            context.getTrivialTypeSourceInfo(callType, location), clang::SC_None, false, true,
            clang::ConstexprSpecKind::Unspecified, location);
        call->setAccess(clang::AS_public);
        auto* parameter =
            clang::ParmVarDecl::Create(context, call, location, location, &context.Idents.get("__p"), pointer,
                                       context.getTrivialTypeSourceInfo(pointer, location), clang::SC_None, nullptr);
        parameter->setScopeInfo(0, 0);
        call->setParams({parameter});
        specialization->addDecl(call);
        specialization->completeDefinition();
        deleter->AddSpecialization(specialization, insertPosition);
        context.getTranslationUnitDecl()->addDecl(specialization);
        invalidateAstCachesLocked(false);
    }

    std::optional<CppTemplateInstantiation> instantiateMakeSharedClassLocked(const CppNativeStruct& structure) const
    {
        if (!ast_ || !ast_->hasSema() || !ast_->getASTContext().getLangOpts().CPlusPlus || options_.macroExpansionOnly)
        {
            return std::nullopt;
        }
        CppTemplateArgument spArg;
        spArg.kind = CppTemplateArgument::Kind::NativeStruct;
        spArg.nativeStruct = std::make_shared<CppNativeStruct>(structure);
        const auto spInst =
            instantiateTemplateLocked("std::shared_ptr", false, std::span<const CppTemplateArgument>(&spArg, 1));
        if (!spInst || !spInst->instantiated || !spInst->clangUsr)
        {
            return spInst;
        }

        auto& context = ast_->getASTContext();
        const clang::QualType mirrorTy = nativeStructMirror(structure);
        if (mirrorTy.isNull())
        {
            return std::nullopt;
        }
        const auto* spTag = findTagByUsrLocked(*spInst->clangUsr);
        if (!spTag)
        {
            return std::nullopt;
        }
        const clang::QualType spTy = context.getCanonicalTagType(spTag);
        const clang::QualType mirrorPtrTy = context.getPointerType(mirrorTy);

        clang::PrintingPolicy policy(context.getLangOpts());
        policy.SuppressTagKeyword = true;
        policy.FullyQualifiedName = true;
        const std::string mirrorSpelling = mirrorTy.getAsString(policy);
        std::uint64_t hash = 1469598103934665603ULL;
        for (const unsigned char c : mirrorSpelling)
        {
            hash ^= c;
            hash *= 1099511628211ULL;
        }
        static constexpr char digits[] = "0123456789abcdef";
        std::string helperName = "__make_shared_class__t";
        for (int shift = 60; shift >= 0; shift -= 4)
        {
            helperName.push_back(digits[(hash >> shift) & 0xF]);
        }

        const auto& sources = context.getSourceManager();
        const auto location = sources.getLocForEndOfFile(sources.getMainFileID());
        if (const auto existing = makeSharedClassHelpers_.find(helperName); existing != makeSharedClassHelpers_.end())
        {
            CppTemplateInstantiation result;
            result.instantiated = true;
            result.name = helperName;
            result.clangUsr = declarationUsr(existing->second);
            result.nonCacheable = true;
            return result;
        }
        auto* tu = context.getTranslationUnitDecl();
        auto* nsIdent = &context.Idents.get("__nsc_rt");
        clang::NamespaceDecl* rtNs = nullptr;
        for (auto* decl : tu->decls())
        {
            if (auto* ns = llvm::dyn_cast<clang::NamespaceDecl>(decl); ns && ns->getIdentifier() == nsIdent)
            {
                rtNs = ns;
                break;
            }
        }
        if (!rtNs)
        {
            rtNs = clang::NamespaceDecl::Create(context, tu, false, location, location, nsIdent, nullptr, false);
            tu->addDecl(rtNs);
        }
        clang::FunctionProtoType::ExtProtoInfo protoInfo;
        const clang::QualType paramTypes[] = {mirrorPtrTy};
        const clang::QualType fnTy = context.getFunctionType(spTy, paramTypes, protoInfo);
        auto* fnIdent = &context.Idents.get(helperName);
        auto* fn = clang::FunctionDecl::Create(context, rtNs, location, location, clang::DeclarationName(fnIdent), fnTy,
                                               context.getTrivialTypeSourceInfo(fnTy, location), clang::SC_None, false,
                                               true, true);
        auto* param = clang::ParmVarDecl::Create(context, fn, location, location, &context.Idents.get("__ptr"),
                                                 mirrorPtrTy, context.getTrivialTypeSourceInfo(mirrorPtrTy, location),
                                                 clang::SC_None, nullptr);
        param->setScopeInfo(0, 0);
        fn->setParams({param});
        rtNs->addDecl(fn);
        makeSharedClassHelpers_.emplace(helperName, fn);
        makeSharedClassHelperDefs_.push_back(
            "inline ::std::shared_ptr<::" + mirrorSpelling + "> " + helperName + "(::" + mirrorSpelling +
            "* __ptr) { return ::std::shared_ptr<::" + mirrorSpelling + ">(__ptr, __class_deleter{}); }\n");
        invalidateAstCachesLocked(false);

        CppTemplateInstantiation result;
        result.instantiated = true;
        result.name = helperName;
        result.clangUsr = declarationUsr(fn);
        result.nonCacheable = true;
        return result;
    }

    MutationRecord takeLastMutationRecord() const override
    {
        std::lock_guard lock(mutex_);
        return std::exchange(lastMutation_, {});
    }

    // EN: T5. The template and arguments of a class template specialization this translation unit declares, so
    //     another session of the project can form the same record (deduceFunctionTemplateCallWithExplicitLocked).
    std::optional<CppRecordSpecialization> describeRecordSpecialization(std::string_view usr) const override
    {
        std::lock_guard lock(mutex_);
        if (!ast_ || !ast_->getASTContext().getLangOpts().CPlusPlus || options_.macroExpansionOnly)
        {
            return std::nullopt;
        }
        const auto* tag = findTagByUsrLocked(usr);
        const auto* specialization = llvm::dyn_cast_or_null<clang::ClassTemplateSpecializationDecl>(tag);
        if (!specialization)
        {
            return std::nullopt;
        }
        return describeSpecializationLocked(*specialization, 0);
    }

    // EN: T5. The builtin spelling builtinTemplateArgumentType takes for this type; empty when it names none.
    static std::string builtinTemplateArgumentSpelling(const clang::ASTContext& context, clang::QualType type)
    {
        static constexpr const char* builtins[] = {
            "bool", "signed char",  "unsigned char", "char16_t",           "wchar_t", "short", "unsigned short",
            "int",  "unsigned int", "long long",     "unsigned long long", "float",   "double"};
        for (const char* name : builtins)
        {
            if (context.hasSameType(builtinTemplateArgumentType(context, name), type))
            {
                return name;
            }
        }
        return {};
    }

    // EN: T5. The description of a specialization; the caller holds the mutex. A type argument with qualifiers, a
    //     pack, a template or an expression argument is not described.
    std::optional<CppRecordSpecialization>
    describeSpecializationLocked(const clang::ClassTemplateSpecializationDecl& specialization, unsigned depth) const
    {
        if (depth > 8)
        {
            return std::nullopt;
        }
        const auto& context = ast_->getASTContext();
        CppRecordSpecialization description;
        description.templateName = specialization.getSpecializedTemplate()->getQualifiedNameAsString();
        for (const auto& argument : specialization.getTemplateArgs().asArray())
        {
            CppTemplateArgument value;
            if (argument.getKind() == clang::TemplateArgument::Integral)
            {
                const clang::QualType type = argument.getIntegralType().getCanonicalType();
                const llvm::APSInt& integral = argument.getAsIntegral();
                value.kind =
                    type->isBooleanType() ? CppTemplateArgument::Kind::Boolean : CppTemplateArgument::Kind::Integral;
                value.boolean = integral.getBoolValue();
                value.integralUnsigned = integral.isUnsigned();
                value.integral = integral.isUnsigned() ? static_cast<std::int64_t>(integral.getZExtValue())
                                                       : integral.getSExtValue();
                if (const auto* enumeration = type->getAsTagDecl())
                {
                    const auto usr = declarationUsr(enumeration);
                    if (!usr)
                    {
                        return std::nullopt;
                    }
                    value.recordUsr = *usr;
                }
                else
                {
                    value.builtin = builtinTemplateArgumentSpelling(context, type);
                    if (value.builtin.empty())
                    {
                        return std::nullopt;
                    }
                }
                description.arguments.push_back(std::move(value));
                continue;
            }
            if (argument.getKind() != clang::TemplateArgument::Type)
            {
                return std::nullopt;
            }
            clang::QualType type = argument.getAsType().getCanonicalType();
            while (type->isPointerType())
            {
                ++value.pointerDepth;
                type = type->getPointeeType().getCanonicalType();
            }
            if (type.hasQualifiers())
            {
                return std::nullopt;
            }
            if (const auto* tag = type->getAsTagDecl())
            {
                const auto usr = declarationUsr(tag);
                if (!usr)
                {
                    return std::nullopt;
                }
                value.recordUsr = *usr;
                if (const auto* nested = llvm::dyn_cast<clang::ClassTemplateSpecializationDecl>(tag))
                {
                    if (auto nestedDescription = describeSpecializationLocked(*nested, depth + 1))
                    {
                        value.recordSpecialization =
                            std::make_shared<const CppRecordSpecialization>(std::move(*nestedDescription));
                    }
                }
            }
            else
            {
                value.builtin = builtinTemplateArgumentSpelling(context, type);
                if (value.builtin.empty())
                {
                    return std::nullopt;
                }
            }
            description.arguments.push_back(std::move(value));
        }
        return description;
    }

    // B-T01-01: resolve nested member typedef/record chain (e.g. `std::vector<T>::iterator`) on a C++ record type.
    clang::QualType resolveNestedMemberTypeLocked(clang::QualType baseType, std::span<const std::string> nestedMembers,
                                                  clang::SourceLocation location) const
    {
        auto& context = ast_->getASTContext();
        auto& sema = postParseSema();
        clang::QualType current = baseType;
        for (const std::string& memberName : nestedMembers)
        {
            if (current.isNull())
            {
                return clang::QualType();
            }
            const auto* record = current->getAsCXXRecordDecl();
            if (!record)
            {
                return clang::QualType();
            }
            if (!record->isCompleteDefinition())
            {
                clang::Sema::SFINAETrap trap(sema);
                if (sema.RequireCompleteType(location, current, clang::diag::err_incomplete_type))
                {
                    return clang::QualType();
                }
                record = current->getAsCXXRecordDecl();
            }
            if (!record || !record->isCompleteDefinition())
            {
                return clang::QualType();
            }
            clang::IdentifierInfo& ident = context.Idents.get(memberName);
            auto lookupResult = record->lookup(clang::DeclarationName(&ident));
            clang::QualType next;
            for (const clang::NamedDecl* found : lookupResult)
            {
                if (const auto* td = llvm::dyn_cast<clang::TypedefNameDecl>(found))
                {
                    next = td->getUnderlyingType();
                    break;
                }
                if (const auto* tag = llvm::dyn_cast<clang::TagDecl>(found))
                {
                    next = context.getCanonicalTagType(tag);
                    break;
                }
            }
            if (next.isNull())
            {
                return clang::QualType();
            }
            current = next.getCanonicalType();
        }
        return current;
    }

    // EN: T5. The record a template argument names in this translation unit: the one with its USR, or else the
    //     specialization its description names, formed and completed here as a C++ unit naming it would. The
    //     formed record must have the same USR, so it is the same C++ type. Null when neither exists.
    const clang::TagDecl* tagForTemplateArgument(const CppTemplateArgument& argument) const
    {
        if (!argument.recordUsr)
        {
            return nullptr;
        }
        if (const auto* tag = findTagByUsrLocked(*argument.recordUsr))
        {
            return tag;
        }
        if (!argument.recordSpecialization)
        {
            return nullptr;
        }
        return formSpecializationLocked(*argument.recordSpecialization, *argument.recordUsr, 0);
    }

    const clang::TagDecl* formSpecializationLocked(const CppRecordSpecialization& description,
                                                   std::string_view expectedUsr, unsigned depth) const
    {
        if (depth > 8)
        {
            return nullptr;
        }
        auto& context = ast_->getASTContext();
        auto& sema = postParseSema();
        clang::ClassTemplateDecl* classTemplate = nullptr;
        ensureTemplatesByNameLocked();
        if (const auto found = cache_.templatesByQualifiedName.find(description.templateName);
            found != cache_.templatesByQualifiedName.end())
        {
            for (const auto& [declaration, isFunction] : found->second)
            {
                if (isFunction)
                {
                    continue;
                }
                classTemplate = llvm::dyn_cast<clang::ClassTemplateDecl>(const_cast<clang::TemplateDecl*>(declaration));
                if (classTemplate)
                {
                    break;
                }
            }
        }
        if (!classTemplate)
        {
            return nullptr;
        }
        const auto& sources = context.getSourceManager();
        const auto location = sources.getLocForEndOfFile(sources.getMainFileID());
        clang::TemplateArgumentListInfo arguments(location, location);
        for (const auto& argument : description.arguments)
        {
            if (argument.kind == CppTemplateArgument::Kind::Type)
            {
                clang::QualType type;
                if (argument.recordUsr)
                {
                    const clang::TagDecl* tag = findTagByUsrLocked(*argument.recordUsr);
                    if (!tag && argument.recordSpecialization)
                    {
                        tag = formSpecializationLocked(*argument.recordSpecialization, *argument.recordUsr, depth + 1);
                    }
                    // NA3: a pointer to a record of another session. / Un puntero a un record de otra sesion.
                    if (!tag && argument.pointerDepth > 0 && !argument.recordSpecialization)
                    {
                        tag = declareForeignRecord(argument.recordQualifiedName);
                    }
                    if (!tag)
                    {
                        return nullptr;
                    }
                    type = context.getCanonicalTagType(tag);
                }
                else
                {
                    type = builtinTemplateArgumentType(context, argument.builtin);
                }
                if (type.isNull())
                {
                    return nullptr;
                }
                for (unsigned level = 0; level < argument.pointerDepth; ++level)
                {
                    type = context.getPointerType(type);
                }
                arguments.addArgument(
                    sema.getTrivialTemplateArgumentLoc(clang::TemplateArgument(type), clang::QualType(), location));
                continue;
            }
            if (argument.kind != CppTemplateArgument::Kind::Integral &&
                argument.kind != CppTemplateArgument::Kind::Boolean)
            {
                return nullptr;
            }
            clang::QualType type;
            if (argument.kind == CppTemplateArgument::Kind::Boolean)
            {
                type = context.BoolTy;
            }
            else if (argument.recordUsr)
            {
                const auto* tag = findTagByUsrLocked(*argument.recordUsr);
                if (!tag || !llvm::isa<clang::EnumDecl>(tag))
                {
                    return nullptr;
                }
                type = context.getCanonicalTagType(tag);
            }
            else
            {
                type = builtinTemplateArgumentType(context, argument.builtin);
            }
            if (type.isNull() || !type->isIntegralOrEnumerationType())
            {
                return nullptr;
            }
            const bool unsignedType = type->isUnsignedIntegerOrEnumerationType();
            llvm::APSInt value(llvm::APInt(context.getIntWidth(type),
                                           argument.kind == CppTemplateArgument::Kind::Boolean
                                               ? std::uint64_t(argument.boolean ? 1 : 0)
                                               : static_cast<std::uint64_t>(argument.integral),
                                           !unsignedType, true),
                               unsignedType);
            arguments.addArgument(
                sema.getTrivialTemplateArgumentLoc(clang::TemplateArgument(context, value, type), type, location));
        }
        clang::QualType type;
        {
            clang::Sema::SFINAETrap trap(sema);
            type = sema.CheckTemplateIdType(clang::ElaboratedTypeKeyword::None, clang::TemplateName(classTemplate),
                                            location, arguments, nullptr, false);
            if (trap.hasErrorOccurred())
            {
                type = clang::QualType();
            }
        }
        if (type.isNull() || type->isDependentType())
        {
            return nullptr;
        }
        const auto* specialization =
            llvm::dyn_cast_or_null<clang::ClassTemplateSpecializationDecl>(type->getAsCXXRecordDecl());
        const auto usr = specialization ? declarationUsr(specialization) : std::nullopt;
        if (!usr || *usr != expectedUsr)
        {
            return nullptr;
        }
        if (sema.RequireCompleteType(location, type, clang::diag::err_incomplete_type))
        {
            return nullptr;
        }
        // The types the specialization names, as for one the header names.
        std::vector<const clang::CXXRecordDecl*> touched;
        instantiateNamedSpecializations(context, sema, type.getCanonicalType(), location, &touched);
        recordTouchedRecordLocked(specialization);
        for (const auto* rec : touched)
        {
            recordTouchedRecordLocked(rec);
        }
        invalidateAstCachesLocked(false);
        return specialization;
    }

    // T13-010: the instantiation; the caller holds the mutex. / La instanciacion; quien llama tiene el mutex.
    std::optional<CppTemplateInstantiation>
    deduceClassTemplate(std::string_view qualifiedName, std::span<const CppTemplateArgument> arguments) const override
    {
        std::lock_guard lock(mutex_);
        lastMutation_ = {};
        if (!ast_ || !ast_->hasSema() || !ast_->getASTContext().getLangOpts().CPlusPlus || options_.macroExpansionOnly)
        {
            return std::nullopt;
        }
        auto& context = ast_->getASTContext();
        auto& sema = postParseSema();
        clang::ClassTemplateDecl* classTemplate = nullptr;
        ensureTemplatesByNameLocked();
        if (const auto found = cache_.templatesByQualifiedName.find(qualifiedName);
            found != cache_.templatesByQualifiedName.end())
        {
            for (const auto& [declaration, isFunction] : found->second)
            {
                if (isFunction)
                {
                    continue;
                }
                if (auto* candidate =
                        llvm::dyn_cast<clang::ClassTemplateDecl>(const_cast<clang::TemplateDecl*>(declaration)))
                {
                    classTemplate = candidate;
                    break;
                }
            }
        }
        if (!classTemplate)
        {
            return std::nullopt;
        }
        const auto& sources = context.getSourceManager();
        const auto location = sources.getLocForEndOfFile(sources.getMainFileID());
        std::vector<clang::Expr*> initializers;
        for (const auto& argument : arguments)
        {
            if (argument.kind != CppTemplateArgument::Kind::Type)
            {
                return std::nullopt;
            }
            clang::QualType type;
            if (argument.recordUsr)
            {
                const auto* tag = findTagByUsrLocked(*argument.recordUsr);
                if (!tag)
                {
                    return std::nullopt;
                }
                type = context.getCanonicalTagType(tag);
            }
            else
            {
                type = builtinTemplateArgumentType(context, argument.builtin);
            }
            if (type.isNull())
            {
                return std::nullopt;
            }
            if (argument.pointeeConst && argument.pointerDepth > 0)
            {
                type = context.getConstType(type);
            }
            for (unsigned depth = 0; depth < argument.pointerDepth; ++depth)
            {
                type = context.getPointerType(type);
            }
            initializers.push_back(new (context) clang::OpaqueValueExpr(
                location, type, argument.lvalue ? clang::VK_LValue : clang::VK_PRValue));
        }
        const auto deduced = context.getDeducedTemplateSpecializationType(
            clang::DeducedKind::Undeduced, clang::QualType(), clang::ElaboratedTypeKeyword::None,
            clang::TemplateName(classTemplate));
        auto* typeSource = context.getTrivialTypeSourceInfo(deduced, location);
        const auto entity = clang::InitializedEntity::InitializeTemporary(context, typeSource);
        const auto kind = clang::InitializationKind::CreateDirect(location, location, location);
        const auto firstDiagnostic = diagnostics_.size();
        clang::QualType specializationType;
        {
            clang::Sema::SFINAETrap trap(sema);
            specializationType = sema.DeduceTemplateSpecializationFromInitializer(
                typeSource, entity, kind, clang::MultiExprArg(initializers.data(), initializers.size()));
            if (trap.hasErrorOccurred())
            {
                specializationType = clang::QualType();
            }
        }
        (void)firstDiagnostic;
        const auto* specialization = specializationType.isNull()
                                         ? nullptr
                                         : llvm::dyn_cast_or_null<clang::ClassTemplateSpecializationDecl>(
                                               specializationType->getAsCXXRecordDecl());
        if (!specialization)
        {
            return std::nullopt;
        }
        // The deduced arguments, as instantiateTemplate takes them. / Los argumentos deducidos.
        static constexpr const char* builtins[] = {
            "bool",           "const char", "signed char",  "unsigned char", "char16_t",           "wchar_t", "short",
            "unsigned short", "int",        "unsigned int", "long long",     "unsigned long long", "float",   "double"};
        std::vector<CppTemplateArgument> deducedArguments;
        for (const auto& argument : specialization->getTemplateArgs().asArray())
        {
            CppTemplateArgument value;
            if (argument.getKind() == clang::TemplateArgument::Integral)
            {
                value.kind = argument.getIntegralType()->isBooleanType() ? CppTemplateArgument::Kind::Boolean
                                                                         : CppTemplateArgument::Kind::Integral;
                value.boolean = argument.getAsIntegral().getBoolValue();
                value.integral = argument.getAsIntegral().getExtValue();
                deducedArguments.push_back(std::move(value));
                continue;
            }
            if (argument.getKind() != clang::TemplateArgument::Type)
            {
                return std::nullopt;
            }
            clang::QualType type = argument.getAsType().getCanonicalType();
            while (type->isPointerType())
            {
                ++value.pointerDepth;
                type = type->getPointeeType().getCanonicalType();
            }
            if (const auto* tag = type->getAsTagDecl())
            {
                const auto usr = declarationUsr(tag);
                if (!usr)
                {
                    return std::nullopt;
                }
                value.recordUsr = *usr;
            }
            else
            {
                for (const auto* name : builtins)
                {
                    if (context.hasSameType(builtinTemplateArgumentType(context, name), type))
                    {
                        value.builtin = name;
                    }
                }
                if (value.builtin.empty())
                {
                    return std::nullopt;
                }
            }
            deducedArguments.push_back(std::move(value));
        }
        return instantiateTemplateLocked(qualifiedName, false, deducedArguments);
    }

    std::optional<CppTemplateInstantiation>
    instantiateTemplateLocked(std::string_view qualifiedName, bool function,
                              std::span<const CppTemplateArgument> arguments) const
    {
        if (!ast_ || !ast_->hasSema() || !ast_->getASTContext().getLangOpts().CPlusPlus)
        {
            return std::nullopt;
        }
        auto& context = ast_->getASTContext();
        auto& sema = postParseSema();
        std::vector<clang::TemplateDecl*> templates;
        std::set<const clang::Decl*> seenTemplates;
        ensureTemplatesByNameLocked();
        if (const auto found = cache_.templatesByQualifiedName.find(qualifiedName);
            found != cache_.templatesByQualifiedName.end())
        {
            for (const auto& [declaration, isFunction] : found->second)
            {
                if (isFunction == function && seenTemplates.insert(declaration->getCanonicalDecl()).second)
                {
                    templates.push_back(const_cast<clang::TemplateDecl*>(declaration));
                }
            }
        }
        if (templates.empty())
        {
            return std::nullopt;
        }

        CppTemplateInstantiation result;
        const auto& sources = context.getSourceManager();
        const auto location = sources.getLocForEndOfFile(sources.getMainFileID());
        const auto firstDiagnostic = diagnostics_.size();
        // A note Clang attaches to the diagnostic before these. / Una nota que Clang une al diagnostico anterior.
        const auto firstNote = diagnostics_.empty() ? std::size_t(0) : diagnostics_.back().notes.size();
        const auto collectDiagnostics = [&]
        {
            bool error = false;
            if (firstDiagnostic)
            {
                for (auto note = firstNote; note < diagnostics_[firstDiagnostic - 1].notes.size(); ++note)
                {
                    result.diagnostics.push_back(describeCppDiagnostic(diagnostics_[firstDiagnostic - 1].notes[note]));
                }
            }
            for (auto index = firstDiagnostic; index < diagnostics_.size(); ++index)
            {
                const auto& diagnostic = diagnostics_[index];
                const bool isError = diagnostic.severity == CppSessionDiagnosticSeverity::Error ||
                                     diagnostic.severity == CppSessionDiagnosticSeverity::Fatal;
                error = error || isError;
                if (!isError && diagnostic.severity != CppSessionDiagnosticSeverity::Note)
                {
                    continue;
                }
                result.diagnostics.push_back(describeCppDiagnostic(diagnostic));
                for (const auto& note : diagnostic.notes)
                {
                    result.diagnostics.push_back(describeCppDiagnostic(note));
                }
            }
            return error;
        };

        // The arguments as a C++ translation unit writes them. / Los argumentos como los escribe una unidad C++.
        clang::PrintingPolicy policy(context.getLangOpts());
        policy.SuppressTagKeyword = true;
        policy.FullyQualifiedName = true;
        std::string key(qualifiedName);
        key += '<';
        clang::TemplateArgumentListInfo explicitArguments(location, location);
        for (std::size_t index = 0; index < arguments.size(); ++index)
        {
            const auto& argument = arguments[index];
            if (index)
            {
                key += ", ";
            }
            // T13-013: a class template for a template template parameter.
            // T13-013: una plantilla de clase para un parametro plantilla de plantilla.
            if (argument.kind == CppTemplateArgument::Kind::Template)
            {
                // T19-005: also an alias template. / Tambien una plantilla alias.
                clang::TemplateDecl* argumentTemplate = nullptr;
                ensureTemplatesByNameLocked();
                if (const auto found = cache_.templatesByQualifiedName.find(argument.templateName);
                    found != cache_.templatesByQualifiedName.end())
                {
                    for (const auto& [declaration, isFunction] : found->second)
                    {
                        if (!isFunction)
                        {
                            argumentTemplate = const_cast<clang::TemplateDecl*>(declaration);
                            break;
                        }
                    }
                }
                if (!argumentTemplate)
                {
                    return std::nullopt;
                }
                key += "template " + argumentTemplate->getQualifiedNameAsString();
                explicitArguments.addArgument(sema.getTrivialTemplateArgumentLoc(
                    clang::TemplateArgument(clang::TemplateName(argumentTemplate)), clang::QualType(), location));
                continue;
            }
            if (argument.kind == CppTemplateArgument::Kind::NativeStruct)
            {
                clang::QualType type =
                    argument.nativeStruct ? nativeStructMirror(*argument.nativeStruct) : clang::QualType();
                if (type.isNull())
                {
                    result.diagnostics.push_back("template argument " + std::to_string(index + 1) +
                                                 " is a NativeSharp struct that has no C++ equivalent");
                    return result;
                }
                if (argument.pointeeConst && argument.pointerDepth > 0)
                {
                    type = context.getConstType(type);
                }
                for (unsigned depth = 0; depth < argument.pointerDepth; ++depth)
                {
                    type = context.getPointerType(type);
                }
                key += type.getCanonicalType().getAsString(policy);
                explicitArguments.addArgument(
                    sema.getTrivialTemplateArgumentLoc(clang::TemplateArgument(type), clang::QualType(), location));
                continue;
            }
            if (argument.kind == CppTemplateArgument::Kind::FunctionPointer)
            {
                const auto resolvePart = [&](const CppTemplateArgument& part) -> clang::QualType
                {
                    clang::QualType type;
                    if (part.kind == CppTemplateArgument::Kind::NativeStruct)
                    {
                        type = part.nativeStruct ? nativeStructMirror(*part.nativeStruct) : clang::QualType();
                    }
                    else if (part.kind == CppTemplateArgument::Kind::Type)
                    {
                        if (part.recordUsr)
                        {
                            const auto* tag = findTagByUsrLocked(*part.recordUsr);
                            if (!tag && part.pointerDepth > 0)
                            {
                                tag = declareForeignRecord(part.recordQualifiedName);
                            }
                            if (!tag)
                            {
                                return clang::QualType();
                            }
                            type = context.getCanonicalTagType(tag);
                            if (!part.nestedMembers.empty())
                            {
                                type = resolveNestedMemberTypeLocked(type, part.nestedMembers, location);
                            }
                        }
                        else
                        {
                            type = part.builtin == "void" ? context.VoidTy
                                                          : builtinTemplateArgumentType(context, part.builtin);
                        }
                    }
                    if (type.isNull())
                    {
                        return type;
                    }
                    if (part.pointeeConst && part.pointerDepth > 0)
                    {
                        type = context.getConstType(type);
                    }
                    for (unsigned depth = 0; depth < part.pointerDepth; ++depth)
                    {
                        type = context.getPointerType(type);
                    }
                    return type;
                };
                if (argument.functionParts.empty())
                {
                    return std::nullopt;
                }
                const clang::QualType resType = resolvePart(argument.functionParts.front());
                std::vector<clang::QualType> paramTypes;
                bool ok = !resType.isNull();
                for (std::size_t p = 1; ok && p < argument.functionParts.size(); ++p)
                {
                    paramTypes.push_back(resolvePart(argument.functionParts[p]));
                    ok = !paramTypes.back().isNull() && !paramTypes.back()->isVoidType();
                }
                if (!ok)
                {
                    return std::nullopt;
                }
                // L-102: `fn(params) -> result` is the function type itself. / Es el tipo funcion mismo.
                const clang::QualType fnType =
                    context.getFunctionType(resType, paramTypes, clang::FunctionProtoType::ExtProtoInfo());
                const clang::QualType fnPtrType = argument.functionTypeOnly ? fnType : context.getPointerType(fnType);
                key += fnPtrType.getCanonicalType().getAsString(policy);
                explicitArguments.addArgument(sema.getTrivialTemplateArgumentLoc(clang::TemplateArgument(fnPtrType),
                                                                                 clang::QualType(), location));
                continue;
            }
            if (argument.kind == CppTemplateArgument::Kind::Type)
            {
                clang::QualType type;
                if (argument.recordUsr)
                {
                    const auto* tag = findTagByUsrLocked(*argument.recordUsr);
                    // NA3: a pointer to it only needs it declared here. / Un puntero solo necesita declararlo aqui.
                    if (!tag && argument.pointerDepth > 0)
                    {
                        tag = declareForeignRecord(argument.recordQualifiedName);
                    }
                    // Another session of the project declares that type. / Otra sesion del proyecto lo declara.
                    if (!tag)
                    {
                        return std::nullopt;
                    }
                    type = context.getCanonicalTagType(tag);
                    if (!argument.nestedMembers.empty())
                    {
                        type = resolveNestedMemberTypeLocked(type, argument.nestedMembers, location);
                    }
                }
                else
                {
                    type = builtinTemplateArgumentType(context, argument.builtin);
                }
                if (type.isNull())
                {
                    result.diagnostics.push_back("template argument " + std::to_string(index + 1) +
                                                 " is not a type that a C++ template argument can name");
                    return result;
                }
                // TC1: `btAlignedObjectArray<byte const*>` is `btAlignedObjectArray<const unsigned char*>`.
                if (argument.pointeeConst && argument.pointerDepth > 0)
                {
                    type = context.getConstType(type);
                }
                for (unsigned depth = 0; depth < argument.pointerDepth; ++depth)
                {
                    type = context.getPointerType(type);
                }
                key += type.getCanonicalType().getAsString(policy);
                explicitArguments.addArgument(
                    sema.getTrivialTemplateArgumentLoc(clang::TemplateArgument(type), clang::QualType(), location));
                continue;
            }
            clang::Expr* value = nullptr;
            if (argument.kind == CppTemplateArgument::Kind::Boolean)
            {
                value = clang::CXXBoolLiteralExpr::Create(context, argument.boolean, context.BoolTy, location);
                key += argument.boolean ? "true" : "false";
            }
            else
            {
                const bool negative = argument.integral < 0 && !argument.integralUnsigned;
                const auto magnitude = negative ? std::uint64_t(0) - static_cast<std::uint64_t>(argument.integral)
                                                : static_cast<std::uint64_t>(argument.integral);
                const bool unsignedMagnitude = magnitude > static_cast<std::uint64_t>(INT64_MAX);
                value = clang::IntegerLiteral::Create(
                    context, llvm::APInt(64, magnitude),
                    unsignedMagnitude ? context.UnsignedLongLongTy : context.LongLongTy, location);
                if (negative)
                {
                    value = clang::UnaryOperator::Create(context, value, clang::UO_Minus, value->getType(),
                                                         clang::VK_PRValue, clang::OK_Ordinary, location, false,
                                                         clang::FPOptionsOverride());
                }
                key += negative ? std::to_string(argument.integral) : std::to_string(magnitude);
            }
            explicitArguments.addArgument(clang::TemplateArgumentLoc(clang::TemplateArgument(value, false), value));
        }
        key += '>';

        if (!function)
        {
            // EN: T19-005. An alias template is checked as C++ checks `A<args>`: Clang substitutes the arguments
            //     into the aliased type.
            // ES: T19-005. Una plantilla alias se comprueba como C++ comprueba `A<args>`: Clang sustituye los
            //     argumentos en el tipo al que da nombre.
            auto* classTemplate = templates.front();
            const bool aliasTemplate = llvm::isa<clang::TypeAliasTemplateDecl>(classTemplate);
            const clang::QualType type =
                sema.CheckTemplateIdType(clang::ElaboratedTypeKeyword::None, clang::TemplateName(classTemplate),
                                         location, explicitArguments, nullptr, false);
            if (collectDiagnostics() || type.isNull() || type->isDependentType())
            {
                if (result.diagnostics.empty())
                {
                    result.diagnostics.push_back("Clang rejected the template arguments");
                }
                return result;
            }
            if (aliasTemplate)
            {
                return describeAliasTarget(context, sema, type, location, result);
            }
            if (sema.RequireCompleteType(location, type, clang::diag::err_incomplete_type) || collectDiagnostics())
            {
                result.diagnostics.clear();
                collectDiagnostics();
                if (result.diagnostics.empty())
                {
                    result.diagnostics.push_back("the specialization is incomplete");
                }
                return result;
            }
            const auto* specialization =
                llvm::dyn_cast_or_null<clang::ClassTemplateSpecializationDecl>(type->getAsCXXRecordDecl());
            const auto name = specialization ? cppSpecializationName(*specialization) : std::nullopt;
            if (!specialization || specialization->isInvalidDecl() || !name)
            {
                result.diagnostics.push_back("the specialization cannot be imported as a NativeSharp type");
                return result;
            }
            // The types that the specialization names, as for one the header names.
            // Los tipos que nombra la especializacion, como para una que nombra el encabezado.
            std::vector<const clang::CXXRecordDecl*> touched;
            instantiateNamedSpecializations(context, sema, type.getCanonicalType(), location, &touched);
            recordTouchedRecordLocked(specialization);
            for (const auto* rec : touched)
            {
                recordTouchedRecordLocked(rec);
            }
            invalidateAstCachesLocked(false);
            result.instantiated = true;
            result.name = *name;
            result.clangUsr = declarationUsr(specialization);
            result.nativeLayouts = nativeStructLayouts_;
            // EN: T19-005. Named through `using` or a namespace alias, the use is written with the namespaces of the
            //     specialization, where NativeSharp imports it.
            // ES: T19-005. Nombrada por `using` o un alias de namespace, el uso se escribe con los namespaces de la
            //     especializacion, donde NativeSharp la importa.
            const auto own = templateNames(*classTemplate);
            if (std::find(own.begin(), own.end(), qualifiedName) == own.end())
            {
                CppTemplateAliasTarget target;
                for (const clang::DeclContext* parent = specialization->getDeclContext();
                     parent && !parent->isTranslationUnit(); parent = parent->getParent())
                {
                    if (const auto* ns = llvm::dyn_cast<clang::NamespaceDecl>(parent))
                    {
                        target.path.insert(target.path.begin(), ns->getNameAsString());
                    }
                }
                target.path.push_back(*name);
                result.aliasTarget = std::move(target);
            }
            return result;
        }

        std::vector<clang::FunctionDecl*> found;
        std::vector<std::string> failures;
        for (auto* candidate : templates)
        {
            auto* functionTemplate = llvm::cast<clang::FunctionTemplateDecl>(candidate);
            clang::TemplateArgumentListInfo copy = explicitArguments;
            clang::sema::TemplateDeductionInfo info(location);
            clang::FunctionDecl* specialization = nullptr;
            const auto outcome = sema.DeduceTemplateArguments(functionTemplate, &copy, specialization, info);
            if (outcome == clang::TemplateDeductionResult::Success && specialization &&
                !specialization->isInvalidDecl())
            {
                found.push_back(specialization);
                continue;
            }
            failures.emplace_back(describeDeduction(outcome));
            if (outcome == clang::TemplateDeductionResult::ConstraintsNotSatisfied)
            {
                sema.DiagnoseUnsatisfiedConstraint(info.AssociatedConstraintsSatisfaction);
            }
        }
        if (found.empty())
        {
            std::string message =
                "no function template '" + std::string(qualifiedName) + "' accepts the template arguments";
            for (std::size_t index = 0; index < failures.size(); ++index)
            {
                message += (index ? "; " : ": ") + failures[index];
            }
            result.diagnostics.push_back(std::move(message));
            collectDiagnostics();
            return result;
        }
        // The definitions, and the ones they use, as their first use would. / Las definiciones, como su primer uso.
        bool instantiated = false;
        for (auto* specialization : found)
        {
            if (!specialization->isDefined() && specialization->isImplicitlyInstantiable())
            {
                sema.InstantiateFunctionDefinition(location, specialization, true, false, true);
                instantiated = true;
            }
        }
        if (instantiated)
        {
            sema.PerformPendingInstantiations();
        }
        if (collectDiagnostics())
        {
            return result;
        }
        result.instantiated = true;
        result.nativeLayouts = nativeStructLayouts_;
        // T19-005: the name does not depend on the name the program wrote (`T::f`, `f` through `using`, `U::f`).
        // T19-005: el nombre no depende del que escribio el programa.
        const auto own = templateNames(*templates.front());
        result.name = cppFunctionSpecializationName(templates.front()->getNameAsString(),
                                                    own.front() + key.substr(qualifiedName.size()));
        result.clangUsr = declarationUsr(found.front());
        // T19-005: named through `using`, as for a class template. / Nombrada por `using`, como una de clase.
        if (std::find(own.begin(), own.end(), qualifiedName) == own.end())
        {
            CppTemplateAliasTarget target;
            for (const clang::DeclContext* parent = found.front()->getDeclContext();
                 parent && !parent->isTranslationUnit(); parent = parent->getParent())
            {
                if (const auto* ns = llvm::dyn_cast<clang::NamespaceDecl>(parent))
                {
                    target.path.insert(target.path.begin(), ns->getNameAsString());
                }
            }
            target.path.push_back(result.name);
            result.aliasTarget = std::move(target);
        }
        for (auto* specialization : found)
        {
            addFunctionSpecializationName(functionSpecializationNames_, specialization->getCanonicalDecl(),
                                          result.name);
            if (const auto usr = declarationUsr(specialization))
            {
                lastMutation_.functionUsrs.push_back(*usr);
            }
        }
        invalidateAstCachesLocked(false);
        return result;
    }

    // EN: T13-005. A call to a function template without explicit arguments: each template with the name
    //     deduces its arguments from the types of the call's arguments (a scalar as a prvalue, a record as an
    //     lvalue, like a NativeSharp variable), as C++ deduction does; Sema instantiates each deduced
    //     specialization and NativeSharp overload resolution chooses among them by the arguments.
    // ES: T13-005. Una llamada a una plantilla de funcion sin argumentos explicitos: cada plantilla con el
    //     nombre deduce sus argumentos de los tipos de los argumentos de la llamada (un escalar como prvalue,
    //     un record como lvalue, como una variable NativeSharp), como la deduccion de C++; Sema instancia cada
    //     especializacion deducida y la resolucion de sobrecarga de NativeSharp elige entre ellas.
    std::optional<CppTemplateInstantiation> deduceFunctionMacroCall(std::string_view name,
                                                                    std::span<const CppTemplateArgument> argumentTypes,
                                                                    const CppMacroCallSite& site) const override
    {
        {
            std::lock_guard lock(mutex_);
            lastMutation_ = {};
            if (ast_)
            {
                if (auto expanded = expandCFunctionMacroCall(name, argumentTypes, &site))
                {
                    return expanded;
                }
            }
        }
        return deduceFunctionTemplateCall(name, argumentTypes);
    }

    std::vector<std::optional<CppTemplateInstantiation>>
    deduceFunctionMacroCallsBatch(std::span<const CppMacroCallRequest> requests) const override
    {
        std::vector<std::optional<CppTemplateInstantiation>> results;
        MutationRecord batchMutation;
        {
            std::lock_guard lock(mutex_);
            lastMutation_ = {};
            if (!ast_)
            {
                return std::vector<std::optional<CppTemplateInstantiation>>(requests.size());
            }
            results = expandCFunctionMacroCallsBatchLocked(requests);
            batchMutation = std::exchange(lastMutation_, {});
        }
        for (std::size_t index = 0; index < requests.size(); ++index)
        {
            if (!results[index])
            {
                results[index] = deduceFunctionTemplateCall(requests[index].name, requests[index].arguments);
                auto sub = takeLastMutationRecord();
                batchMutation.recordUsrs.insert(batchMutation.recordUsrs.end(), sub.recordUsrs.begin(),
                                                sub.recordUsrs.end());
                batchMutation.functionUsrs.insert(batchMutation.functionUsrs.end(), sub.functionUsrs.begin(),
                                                  sub.functionUsrs.end());
                batchMutation.macroWrappers.insert(batchMutation.macroWrappers.end(), sub.macroWrappers.begin(),
                                                   sub.macroWrappers.end());
            }
        }
        {
            std::lock_guard lock(mutex_);
            lastMutation_ = std::move(batchMutation);
        }
        return results;
    }

    std::optional<std::string> macroDefinitionProvenance(std::string_view name) const override
    {
        std::lock_guard lock(mutex_);
        if (!ast_ || name.empty())
        {
            return std::nullopt;
        }
        auto& preprocessor = ast_->getPreprocessor();
        const auto& sources = ast_->getSourceManager();
        auto* identifier = preprocessor.getIdentifierInfo(name);
        const auto* info = identifier ? preprocessor.getMacroInfo(identifier) : nullptr;
        const bool functionAlias = info && !info->isFunctionLike() && macroAliasesFunction(*info);
        if (!info || (!info->isFunctionLike() && !functionAlias) || info->isBuiltinMacro())
        {
            return std::nullopt;
        }
        const auto definition = info->getDefinitionLoc();
        if (definition.isInvalid() || !definition.isFileID() || sources.isWrittenInBuiltinFile(definition) ||
            sources.isWrittenInCommandLineFile(definition) || sources.isWrittenInScratchSpace(definition))
        {
            return std::nullopt;
        }
        const auto fileHash = fileBufferHashLocked(sources.getFileID(definition));
        if (!fileHash)
        {
            return std::nullopt;
        }
        return *fileHash + ":" + std::to_string(sources.getFileOffset(definition));
    }

    std::optional<std::string> functionTemplateProvenance(std::string_view qualifiedName) const override
    {
        std::lock_guard lock(mutex_);
        if (!ast_ || !ast_->getASTContext().getLangOpts().CPlusPlus || options_.macroExpansionOnly ||
            qualifiedName.empty())
        {
            return std::nullopt;
        }
        ensureTemplatesByNameLocked();
        const auto found = cache_.templatesByQualifiedName.find(qualifiedName);
        if (found == cache_.templatesByQualifiedName.end())
        {
            return std::nullopt;
        }
        const auto& sources = ast_->getSourceManager();
        std::vector<std::string> parts;
        for (const auto& [declaration, isFunction] : found->second)
        {
            if (!isFunction)
            {
                continue;
            }
            const auto loc = declaration->getLocation();
            if (loc.isInvalid() || !loc.isFileID())
            {
                return std::nullopt;
            }
            const auto fileHash = fileBufferHashLocked(sources.getFileID(loc));
            if (!fileHash)
            {
                return std::nullopt;
            }
            parts.push_back(*fileHash + ":" + std::to_string(sources.getFileOffset(loc)));
        }
        if (parts.empty())
        {
            return std::nullopt;
        }
        std::sort(parts.begin(), parts.end());
        parts.erase(std::unique(parts.begin(), parts.end()), parts.end());
        std::string combined;
        for (const auto& part : parts)
        {
            if (!combined.empty())
            {
                combined.push_back(';');
            }
            combined += part;
        }
        return combined;
    }

    std::optional<CppTemplateInstantiation>
    deduceFunctionTemplateCall(std::string_view qualifiedName,
                               std::span<const CppTemplateArgument> argumentTypes) const override
    {
        return deduceFunctionTemplateCallWithExplicit(qualifiedName, argumentTypes, {});
    }

    std::optional<CppTemplateInstantiation>
    deduceFunctionTemplateCallWithExplicit(std::string_view qualifiedName,
                                           std::span<const CppTemplateArgument> argumentTypes,
                                           std::span<const CppTemplateArgument> explicitTypes) const override
    {
        std::lock_guard lock(mutex_);
        lastMutation_ = {};
        auto result = deduceFunctionTemplateCallWithExplicitLocked(qualifiedName, argumentTypes, explicitTypes);
        // STL: repeated after a reparse, as the instantiations are (a call deduced before the members are
        //     imported). / Se repite tras un nuevo analisis, como las instanciaciones.
        if (result && result->instantiated)
        {
            templateDeductions_.push_back({std::string(qualifiedName),
                                           {argumentTypes.begin(), argumentTypes.end()},
                                           {explicitTypes.begin(), explicitTypes.end()}});
        }
        return result;
    }

    // The deduction; the caller holds the mutex. / La deduccion; quien llama tiene el mutex.
    std::optional<CppTemplateInstantiation>
    deduceFunctionTemplateCallWithExplicitLocked(std::string_view qualifiedName,
                                                 std::span<const CppTemplateArgument> argumentTypes,
                                                 std::span<const CppTemplateArgument> explicitTypes) const
    {
        // T19-003: a call to a function-like macro. / Una llamada a una macro de funcion.
        if (ast_)
        {
            if (auto expanded = expandCFunctionMacroCall(qualifiedName, argumentTypes))
            {
                return expanded;
            }
        }
        if (ast_ && !ast_->getASTContext().getLangOpts().CPlusPlus)
        {
            return std::nullopt;
        }
        if (!ast_ || !ast_->hasSema() || !ast_->getASTContext().getLangOpts().CPlusPlus)
        {
            return std::nullopt;
        }
        auto& context = ast_->getASTContext();
        auto& sema = postParseSema();
        std::vector<clang::FunctionTemplateDecl*> templates;
        std::set<const clang::Decl*> seenTemplates;
        // EN: X2. `@member:<record USR>::<name>`: the member function templates of that record (and of its public
        //     bases) named so, for `m.add(40)` or `M.twice(21)`.
        // ES: X2. Las plantillas de funcion miembro de ese record (y de sus bases publicas) con ese nombre.
        // EN: X2. `@operator:<record USR>::operator<op>`: the operator function templates of the record's namespace
        //     (argument-dependent lookup), such as std's `operator==` of basic_string.
        // ES: X2. Las plantillas de funcion operador del namespace del record (busqueda dependiente de argumentos).
        if (qualifiedName.starts_with("@operator:"))
        {
            const auto separator = qualifiedName.rfind("::");
            if (separator == std::string_view::npos || separator < 10)
            {
                return std::nullopt;
            }
            const auto* tag = findTagByUsrLocked(qualifiedName.substr(10, separator - 10));
            const auto operatorName = qualifiedName.substr(separator + 2);
            const auto* enclosing = tag ? tag->getDeclContext()->getEnclosingNamespaceContext() : nullptr;
            const auto* ns = enclosing ? llvm::dyn_cast<clang::NamespaceDecl>(enclosing) : nullptr;
            const auto collect = [&](std::string_view name)
            {
                if (ns)
                {
                    for (const auto* redeclaration : ns->redecls())
                    {
                        for (auto* member : redeclaration->decls())
                        {
                            if (auto* functionTemplate = llvm::dyn_cast<clang::FunctionTemplateDecl>(member);
                                functionTemplate && functionTemplate->getNameAsString() == name &&
                                seenTemplates.insert(functionTemplate->getCanonicalDecl()).second)
                            {
                                templates.push_back(functionTemplate);
                            }
                        }
                    }
                }
            };
            collect(operatorName);
            // X2: in C++20 a `!=` with no template of its own is rewritten from `==`; the `==` specialization
            //     publishes the negating `!=`. / En C++20 un `!=` sin plantilla propia se reescribe desde `==`.
            if (operatorName == "operator!=" && context.getLangOpts().CPlusPlus20)
            {
                collect("operator==");
            }
            // X2: `<`, `<=`, `>`, `>=` are rewritten from `<=>`. / Se reescriben desde `<=>`.
            if ((operatorName == "operator<" || operatorName == "operator<=" || operatorName == "operator>" ||
                 operatorName == "operator>=") &&
                context.getLangOpts().CPlusPlus20)
            {
                collect("operator<=>");
            }
        }
        else if (qualifiedName.starts_with("@member:"))
        {
            const auto separator = qualifiedName.rfind("::");
            if (separator == std::string_view::npos || separator < 8)
            {
                return std::nullopt;
            }
            const auto recordUsr = qualifiedName.substr(8, separator - 8);
            const auto memberName = qualifiedName.substr(separator + 2);
            const auto* tag = findTagByUsrLocked(recordUsr);
            const auto* record = tag ? llvm::dyn_cast<clang::CXXRecordDecl>(tag) : nullptr;
            std::vector<const clang::CXXRecordDecl*> pending;
            if (record && record->getDefinition())
            {
                pending.push_back(record->getDefinition());
            }
            for (std::size_t index = 0; index < pending.size(); ++index)
            {
                for (auto* member : pending[index]->decls())
                {
                    if (auto* memberTemplate = llvm::dyn_cast<clang::FunctionTemplateDecl>(member);
                        memberTemplate && memberTemplate->getNameAsString() == memberName &&
                        memberTemplate->getAccess() == clang::AS_public &&
                        seenTemplates.insert(memberTemplate->getCanonicalDecl()).second)
                    {
                        templates.push_back(memberTemplate);
                    }
                }
                for (const auto& base : pending[index]->bases())
                {
                    if (const auto* baseRecord = base.getType()->getAsCXXRecordDecl();
                        baseRecord && baseRecord->getDefinition() && base.getAccessSpecifier() == clang::AS_public)
                    {
                        pending.push_back(baseRecord->getDefinition());
                    }
                }
            }
        }
        // EN: T6. `@constructor:<record USR>`: the constructor templates of that record, for a construction
        //     (`new glm.vec3(v4)` and GLM's `template<typename U, qualifier P> vec(vec<4, U, P> const&)`). Access is
        //     checked later on the selected constructor, as for any C++ constructor (T7); constructors are not
        //     inherited, so the bases are not searched.
        else if (qualifiedName.starts_with("@constructor:"))
        {
            const auto* tag = findTagByUsrLocked(qualifiedName.substr(std::string_view("@constructor:").size()));
            const auto* record = tag ? llvm::dyn_cast<clang::CXXRecordDecl>(tag) : nullptr;
            if (record && record->getDefinition())
            {
                for (auto* member : record->getDefinition()->decls())
                {
                    if (auto* constructorTemplate = llvm::dyn_cast<clang::FunctionTemplateDecl>(member);
                        constructorTemplate &&
                        llvm::isa<clang::CXXConstructorDecl>(constructorTemplate->getTemplatedDecl()) &&
                        seenTemplates.insert(constructorTemplate->getCanonicalDecl()).second)
                    {
                        templates.push_back(constructorTemplate);
                    }
                }
            }
        }
        else
        {
            ensureTemplatesByNameLocked();
            if (const auto found = cache_.templatesByQualifiedName.find(qualifiedName);
                found != cache_.templatesByQualifiedName.end())
            {
                for (const auto& [declaration, isFunction] : found->second)
                {
                    if (isFunction && seenTemplates.insert(declaration->getCanonicalDecl()).second)
                    {
                        templates.push_back(const_cast<clang::FunctionTemplateDecl*>(
                            llvm::cast<clang::FunctionTemplateDecl>(declaration)));
                    }
                }
            }
        }
        if (templates.empty())
        {
            return std::nullopt;
        }
        CppTemplateInstantiation result;
        // X2: the namespaces of the record of a member function template. / Los namespaces de su record.
        if (qualifiedName.starts_with("@member:"))
        {
            std::vector<std::string> namespaces;
            for (const clang::DeclContext* parent = templates.front()->getDeclContext()->getEnclosingNamespaceContext();
                 parent && !parent->isTranslationUnit(); parent = parent->getParent())
            {
                if (const auto* ns = llvm::dyn_cast<clang::NamespaceDecl>(parent))
                {
                    namespaces.insert(namespaces.begin(), ns->getNameAsString());
                }
            }
            result.memberNamespace = std::move(namespaces);
        }
        const auto& sources = context.getSourceManager();
        const auto location = sources.getLocForEndOfFile(sources.getMainFileID());
        std::vector<clang::Expr*> arguments;
        // FN1: the C++ type of one part (result or parameter) of a FunctionPointer argument. / El tipo C++ de una parte
        //     (resultado o parametro) de un argumento FunctionPointer.
        const auto functionPartType = [&](const CppTemplateArgument& part)
        {
            clang::QualType type;
            if (part.kind == CppTemplateArgument::Kind::NativeStruct)
            {
                type = part.nativeStruct ? nativeStructMirror(*part.nativeStruct) : clang::QualType();
            }
            else if (part.kind == CppTemplateArgument::Kind::Type)
            {
                if (part.recordUsr)
                {
                    const auto* tag = tagForTemplateArgument(part);
                    if (!tag)
                    {
                        return type;
                    }
                    type = context.getCanonicalTagType(tag);
                    if (!part.nestedMembers.empty())
                    {
                        type = resolveNestedMemberTypeLocked(type, part.nestedMembers, location);
                    }
                }
                else
                {
                    type = part.builtin == "void" ? context.VoidTy : builtinTemplateArgumentType(context, part.builtin);
                }
            }
            else
            {
                return type;
            }
            if (type.isNull())
            {
                return type;
            }
            if (part.pointeeConst && part.pointerDepth > 0)
            {
                type = context.getConstType(type);
            }
            for (unsigned depth = 0; depth < part.pointerDepth; ++depth)
            {
                type = context.getPointerType(type);
            }
            return type;
        };
        for (const auto& argument : argumentTypes)
        {
            // EN: FN1. A NativeSharp static function passed by name (`quickSort(compareFunc)`) is a prvalue pointer to
            //     a C function of its signature, as the C++ name of a function decays to one in a call argument.
            // ES: FN1. Una funcion static NativeSharp pasada por nombre es un prvalue puntero a funcion C de su firma,
            //     como el nombre C++ de una funcion decae a uno en un argumento de llamada.
            if (argument.kind == CppTemplateArgument::Kind::FunctionPointer)
            {
                if (argument.functionParts.empty())
                {
                    return std::nullopt;
                }
                const clang::QualType resultType = functionPartType(argument.functionParts.front());
                std::vector<clang::QualType> parameterTypes;
                bool complete = !resultType.isNull();
                for (std::size_t part = 1; complete && part < argument.functionParts.size(); ++part)
                {
                    parameterTypes.push_back(functionPartType(argument.functionParts[part]));
                    complete = !parameterTypes.back().isNull() && !parameterTypes.back()->isVoidType();
                }
                if (!complete)
                {
                    result.diagnostics.push_back("argument " + std::to_string(&argument - argumentTypes.data() + 1) +
                                                 " is a function whose signature has no C++ equivalent");
                    return result;
                }
                const clang::QualType functionType =
                    context.getFunctionType(resultType, parameterTypes, clang::FunctionProtoType::ExtProtoInfo());
                arguments.push_back(new (context) clang::OpaqueValueExpr(location, context.getPointerType(functionType),
                                                                         clang::VK_PRValue));
                continue;
            }
            // MM1: a NativeSharp struct argument is its C++ mirror (a functor). / Un argumento struct NativeSharp es
            //     su espejo C++ (un functor).
            if (argument.kind != CppTemplateArgument::Kind::Type &&
                argument.kind != CppTemplateArgument::Kind::NativeStruct)
            {
                return std::nullopt;
            }
            clang::QualType type;
            if (argument.kind == CppTemplateArgument::Kind::NativeStruct)
            {
                type = argument.nativeStruct ? nativeStructMirror(*argument.nativeStruct) : clang::QualType();
                if (type.isNull())
                {
                    result.diagnostics.push_back("argument " + std::to_string(&argument - argumentTypes.data() + 1) +
                                                 " is a NativeSharp struct that has no C++ equivalent");
                    return result;
                }
            }
            else if (argument.recordUsr)
            {
                // T5: also a specialization this unit never named, formed from its description.
                const auto* tag = tagForTemplateArgument(argument);
                // EN: T4a. This unit declares the template but cannot name the argument's record: the call is
                //     answered with that reason instead of silently, so its diagnostic is not left without notes.
                //     A member or operator lookup keeps the silent answer, whose caller has its own diagnostic.
                if (!tag && qualifiedName.starts_with("@"))
                {
                    return std::nullopt;
                }
                if (!tag)
                {
                    result.diagnostics.push_back("argument " + std::to_string(&argument - argumentTypes.data() + 1) +
                                                 " has a C++ record type that the translation unit declaring '" +
                                                 std::string(qualifiedName) + "' neither declares nor can form");
                    return result;
                }
                type = context.getCanonicalTagType(tag);
            }
            else
            {
                type = builtinTemplateArgumentType(context, argument.builtin);
            }
            if (type.isNull() || type->isVoidType())
            {
                result.diagnostics.push_back("a call argument has no C++ type");
                return result;
            }
            if (argument.pointeeConst && argument.pointerDepth > 0)
            {
                type = context.getConstType(type);
            }
            for (unsigned depth = 0; depth < argument.pointerDepth; ++depth)
            {
                type = context.getPointerType(type);
            }
            // STL: an `in` place is a const lvalue. / Un lugar `in` es un lvalue const.
            if (argument.constQualified)
            {
                type = context.getConstType(type);
            }
            const auto valueKind =
                argument.lvalue || (type->isRecordType() && !argument.prvalue) ? clang::VK_LValue : clang::VK_PRValue;
            arguments.push_back(new (context) clang::OpaqueValueExpr(location, type, valueKind));
        }
        // X2: the explicit template type arguments. / Los argumentos de tipo de plantilla explicitos.
        clang::TemplateArgumentListInfo explicitArguments(location, location);
        for (const auto& argument : explicitTypes)
        {
            clang::QualType type;
            if (argument.kind == CppTemplateArgument::Kind::FunctionPointer)
            {
                if (argument.functionParts.empty())
                {
                    return std::nullopt;
                }
                const clang::QualType resType = functionPartType(argument.functionParts.front());
                std::vector<clang::QualType> paramTypes;
                bool complete = !resType.isNull();
                for (std::size_t part = 1; complete && part < argument.functionParts.size(); ++part)
                {
                    paramTypes.push_back(functionPartType(argument.functionParts[part]));
                    complete = !paramTypes.back().isNull() && !paramTypes.back()->isVoidType();
                }
                if (!complete)
                {
                    return std::nullopt;
                }
                type = context.getFunctionType(resType, paramTypes, clang::FunctionProtoType::ExtProtoInfo());
                if (!argument.functionTypeOnly)
                {
                    type = context.getPointerType(type); // L-102
                }
            }
            else if (argument.kind == CppTemplateArgument::Kind::NativeStruct)
            {
                type = argument.nativeStruct ? nativeStructMirror(*argument.nativeStruct) : clang::QualType();
                if (type.isNull())
                {
                    return std::nullopt;
                }
                if (argument.pointeeConst && argument.pointerDepth > 0)
                {
                    type = context.getConstType(type);
                }
                for (unsigned depth = 0; depth < argument.pointerDepth; ++depth)
                {
                    type = context.getPointerType(type);
                }
            }
            else if (argument.kind == CppTemplateArgument::Kind::Type)
            {
                if (argument.recordUsr)
                {
                    const auto* tag = tagForTemplateArgument(argument);
                    if (!tag)
                    {
                        return std::nullopt;
                    }
                    type = context.getCanonicalTagType(tag);
                    if (!argument.nestedMembers.empty())
                    {
                        type = resolveNestedMemberTypeLocked(type, argument.nestedMembers, location);
                    }
                }
                else
                {
                    type = builtinTemplateArgumentType(context, argument.builtin);
                }
                if (type.isNull())
                {
                    return std::nullopt;
                }
                if (argument.pointeeConst && argument.pointerDepth > 0)
                {
                    type = context.getConstType(type);
                }
                for (unsigned depth = 0; depth < argument.pointerDepth; ++depth)
                {
                    type = context.getPointerType(type);
                }
            }
            else
            {
                return std::nullopt;
            }
            explicitArguments.addArgument(clang::TemplateArgumentLoc(clang::TemplateArgument(type),
                                                                     context.getTrivialTypeSourceInfo(type, location)));
        }
        const auto firstDiagnostic = diagnostics_.size();
        std::vector<clang::FunctionDecl*> found;
        std::vector<std::string> failures;
        for (auto* functionTemplate : templates)
        {
            clang::sema::TemplateDeductionInfo info(location);
            clang::FunctionDecl* specialization = nullptr;
            clang::TemplateArgumentListInfo explicitCopy = explicitArguments;
            const auto outcome = sema.DeduceTemplateArguments(
                functionTemplate, explicitTypes.empty() ? nullptr : &explicitCopy, arguments, specialization, info,
                false, false, false, clang::QualType(), clang::Expr::Classification(), false,
                [](llvm::ArrayRef<clang::QualType>, bool)
                {
                    return false;
                });
            if (outcome == clang::TemplateDeductionResult::Success && specialization &&
                !specialization->isInvalidDecl())
            {
                found.push_back(specialization);
                continue;
            }
            failures.emplace_back(describeDeduction(outcome));
            if (outcome == clang::TemplateDeductionResult::ConstraintsNotSatisfied)
            {
                sema.DiagnoseUnsatisfiedConstraint(info.AssociatedConstraintsSatisfaction);
            }
        }
        const auto collectDiagnostics = [&]
        {
            bool error = false;
            for (auto index = firstDiagnostic; index < diagnostics_.size(); ++index)
            {
                const auto& diagnostic = diagnostics_[index];
                const bool isError = diagnostic.severity == CppSessionDiagnosticSeverity::Error ||
                                     diagnostic.severity == CppSessionDiagnosticSeverity::Fatal;
                error = error || isError;
                if (!isError && diagnostic.severity != CppSessionDiagnosticSeverity::Note)
                {
                    continue;
                }
                result.diagnostics.push_back(describeCppDiagnostic(diagnostic));
                for (const auto& note : diagnostic.notes)
                {
                    result.diagnostics.push_back(describeCppDiagnostic(note));
                }
            }
            return error;
        };
        if (found.empty())
        {
            std::string message = "no function template '" + std::string(qualifiedName) +
                                  "' can deduce its template arguments from the call";
            for (std::size_t index = 0; index < failures.size(); ++index)
            {
                message += (index ? "; " : ": ") + failures[index];
            }
            result.diagnostics.push_back(std::move(message));
            collectDiagnostics();
            return result;
        }
        // EN: L-020. When several function templates of one name deduce from the call, C++ keeps only the most
        //     specialized ones ([temp.func.order]): `glm::value_ptr(mat<4, 4, T, Q> const&)` is chosen over the
        //     generic `glm::value_ptr(genType const&)`. Without this partial ordering both specializations reached
        //     NativeSharp's overload resolution and the call was reported ambiguous. Only free function templates
        //     are ordered here; member and rewritten-operator lookups keep every specialization, as before.
        // ES: L-020. Si varias plantillas de funcion de un nombre deducen de la llamada, C++ conserva solo las mas
        //     especializadas ([temp.func.order]): se elige `glm::value_ptr(mat<4, 4, T, Q> const&)` sobre la
        //     generica `glm::value_ptr(genType const&)`. Sin este orden parcial ambas especializaciones llegaban a la
        //     resolucion de sobrecargas de NativeSharp y la llamada se informaba ambigua. Solo se ordenan plantillas
        //     de funciones libres; las busquedas de miembros y de operadores reescritos conservan todas, como antes.
        // EN: Member function templates are ordered as well ([temp.func.order] applies to them, the implicit object
        //     parameter aside): for `v += w` with GLM's `operator+=(U)` and `operator+=(vec<3, U, Q> const&)`, C++
        //     calls the second and never instantiates the first, whose body does not compile for a vector.
        // ES: Las plantillas de funcion miembro tambien se ordenan: para `v += w` C++ llama a
        //     `operator+=(vec<3, U, Q> const&)` y nunca instancia `operator+=(U)`, cuyo cuerpo no compila con un
        //     vector.
        // T6: constructor templates too. / Tambien las plantillas de constructor.
        if (found.size() > 1 && (!qualifiedName.starts_with("@") || qualifiedName.starts_with("@member:") ||
                                 qualifiedName.starts_with("@constructor:")))
        {
            std::vector<clang::FunctionDecl*> mostSpecialized;
            for (auto* candidate : found)
            {
                bool dominated = false;
                for (auto* other : found)
                {
                    if (other == candidate || !candidate->getPrimaryTemplate() || !other->getPrimaryTemplate())
                    {
                        continue;
                    }
                    // A non-static member template is ordered with its object type, as Clang's overload resolution
                    // does. / Una plantilla miembro no estatica se ordena con el tipo de su objeto.
                    clang::QualType candidateObject;
                    clang::QualType otherObject;
                    const auto* candidateMethod = llvm::dyn_cast<clang::CXXMethodDecl>(candidate);
                    const auto* otherMethod = llvm::dyn_cast<clang::CXXMethodDecl>(other);
                    // EN: L-146. A constructor template too: Clang's overload resolution passes its class as the object
                    //     type, and Sema forms the implicit object parameter of a non-static member from it (a null
                    //     type faulted ordering std::pair's constructor templates).
                    // ES: L-146. Tambien una plantilla de constructor: la resolucion de sobrecargas de Clang pasa su
                    //     clase como tipo objeto (un tipo nulo fallaba al ordenar los constructores de std::pair).
                    if (candidateMethod && otherMethod && !candidateMethod->isStatic() && !otherMethod->isStatic())
                    {
                        candidateObject = context.getCanonicalTagType(candidateMethod->getParent());
                        otherObject = context.getCanonicalTagType(otherMethod->getParent());
                    }
                    auto* better = sema.getMoreSpecializedTemplate(
                        candidate->getPrimaryTemplate(), other->getPrimaryTemplate(), location, clang::TPOC_Call,
                        static_cast<unsigned>(arguments.size()), candidateObject, otherObject);
                    if (better == other->getPrimaryTemplate())
                    {
                        dominated = true;
                        break;
                    }
                }
                if (!dominated)
                {
                    mostSpecialized.push_back(candidate);
                }
            }
            if (!mostSpecialized.empty())
            {
                found = std::move(mostSpecialized);
            }
        }
        bool instantiated = false;
        for (auto* specialization : found)
        {
            if (!specialization->isDefined() && specialization->isImplicitlyInstantiable())
            {
                sema.InstantiateFunctionDefinition(location, specialization, true, false, true);
                instantiated = true;
            }
        }
        if (instantiated)
        {
            sema.PerformPendingInstantiations();
        }
        if (collectDiagnostics())
        {
            return result;
        }
        result.instantiated = true;
        result.name = templates.front()->getNameAsString();
        result.clangUsr = declarationUsr(found.front());
        // T6: the records snapshot captures these as constructors of their record. / El snapshot los captura.
        if (qualifiedName.starts_with("@constructor:"))
        {
            for (auto* specialization : found)
            {
                if (const auto usr = declarationUsr(specialization))
                {
                    deducedConstructorUsrs_.insert(*usr);
                }
                if (const auto* ctor = llvm::dyn_cast<clang::CXXMethodDecl>(specialization))
                {
                    recordTouchedRecordLocked(ctor->getParent());
                }
            }
        }
        // X2: each specialization keeps its own template's name (a `!=` request also deduces `==` ones). / Cada
        //     especializacion conserva el nombre de su propia plantilla.
        for (auto* specialization : found)
        {
            addFunctionSpecializationName(functionSpecializationNames_, specialization->getCanonicalDecl(),
                                          specialization->getPrimaryTemplate()
                                              ? specialization->getPrimaryTemplate()->getNameAsString()
                                              : result.name);
            if (const auto usr = declarationUsr(specialization))
            {
                lastMutation_.functionUsrs.push_back(*usr);
            }
            // A deduced function can introduce its return record even when the
            // record is not named by any other declaration in the header.
            // Include it in the incremental snapshot consumed on a cache hit.
            const clang::QualType resultType = specialization->getReturnType().getNonReferenceType();
            if (const auto* record = resultType->getAsCXXRecordDecl())
            {
                recordTouchedRecordLocked(record);
            }
        }
        invalidateAstCachesLocked(false);
        return result;
    }

    std::vector<CppInstantiationFailure> cppInstantiationFailures() const override
    {
        std::lock_guard lock(mutex_);
        return instantiationFailures_;
    }

    // SE1: the errors Clang reported from the diagnostic at `first` on, each followed by its notes.
    std::vector<std::string> describeErrorsSinceLocked(std::size_t first) const
    {
        std::vector<std::string> lines;
        for (auto index = first; index < diagnostics_.size(); ++index)
        {
            const auto& diagnostic = diagnostics_[index];
            if (diagnostic.severity != CppSessionDiagnosticSeverity::Error &&
                diagnostic.severity != CppSessionDiagnosticSeverity::Fatal)
            {
                continue;
            }
            lines.push_back(describeCppDiagnostic(diagnostic));
            for (const auto& note : diagnostic.notes)
            {
                lines.push_back(describeCppDiagnostic(note));
            }
        }
        return lines;
    }

    // SE1: the qualified name of a declaration with its template arguments, as Clang writes it in a diagnostic.
    // EN: SC1. Sema is used after the parse of the translation unit (instantiations, implicit members, deductions),
    //     when the parser that owned the translation-unit scope is gone and Sema::TUScope still points to its deleted
    //     scope. Work that reaches that scope then read freed memory: the implicit copy assignment of a record with
    //     an array member looks `__builtin_memcpy` up there. A translation-unit scope owned by the session is
    //     installed before Sema is used, and replaced when the session parses a new translation unit.
    clang::Sema& postParseSema() const
    {
        auto& sema = ast_->getSema();
        auto* translationUnit = ast_->getASTContext().getTranslationUnitDecl();
        if (!translationUnitScope_ || translationUnitScopeOwner_ != ast_.get() ||
            translationUnitScope_->getEntity() != translationUnit)
        {
            translationUnitScope_ =
                std::make_unique<clang::Scope>(nullptr, clang::Scope::DeclScope, sema.getDiagnostics());
            translationUnitScope_->setEntity(translationUnit);
            translationUnitScopeOwner_ = ast_.get();
        }
        sema.TUScope = translationUnitScope_.get();
        return sema;
    }

    static std::string declarationNameForDiagnostic(const clang::Decl& declaration)
    {
        const auto* named = llvm::dyn_cast<clang::NamedDecl>(&declaration);
        if (named == nullptr)
        {
            return {};
        }
        std::string name;
        llvm::raw_string_ostream stream(name);
        named->getNameForDiagnostic(stream, named->getASTContext().getPrintingPolicy(), true);
        return name;
    }

    // SE1: records that the definition of `symbol`, the C++ declaration `declaration`, could not be produced, with
    //     the reason Clang gave or, when it gave none, `fallback`.
    void recordInstantiationFailureLocked(const std::string& symbol, const clang::Decl& declaration,
                                          std::vector<std::string> diagnostics, std::string_view fallback) const
    {
        CppInstantiationFailure failure;
        failure.symbol = symbol;
        failure.declaration = declarationNameForDiagnostic(declaration);
        failure.diagnostics = std::move(diagnostics);
        if (failure.diagnostics.empty())
        {
            failure.diagnostics.emplace_back(fallback);
        }
        instantiationFailures_.push_back(std::move(failure));
    }

    // SE1: records a failure for every requested definition of a module that Clang did not produce.
    void recordModuleFailureLocked(const std::vector<std::pair<clang::GlobalDecl, std::string>>& selected,
                                   std::size_t firstDiagnostic, std::string_view fallback) const
    {
        const auto diagnostics = describeErrorsSinceLocked(firstDiagnostic);
        for (const auto& [declaration, name] : selected)
        {
            recordInstantiationFailureLocked(name, *declaration.getDecl(), diagnostics, fallback);
        }
    }

    // EN: SE1. Clang's code generator discards its whole module when the diagnostics engine has recorded an error.
    //     An error recorded before code generation starts belongs to an earlier request of this session (a
    //     completion or a deduction that NSC tried and that already received its result); it says nothing about the
    //     definitions emitted now. Code generation therefore starts with a clean error count, so that an error
    //     counted while it runs belongs to that emission. A fatal error leaves the session unusable and is kept.
    void clearEarlierErrorsLocked() const
    {
        auto& engine = ast_->getDiagnostics();
        if (engine.hasErrorOccurred() && !engine.hasFatalErrorOccurred())
        {
            engine.Reset(/*soft=*/true);
        }
    }

    std::optional<std::string> emitCppInlineIR(const std::vector<std::string>& symbols,
                                               std::vector<std::string>& emitted,
                                               CppDebugInformation debugInformation) const override
    {
        emitted.clear();
        std::lock_guard lock(mutex_);
        llvm::LLVMContext llvmContext;
        auto module = emitCppInlineModuleLocked(symbols, emitted, debugInformation, llvmContext);
        if (!module || emitted.empty())
        {
            return std::nullopt;
        }
        std::string ir;
        llvm::raw_string_ostream stream(ir);
        module->print(stream, nullptr);
        return ir;
    }

    bool emitCppInlineBitcodeChunks(const std::vector<std::string>& symbols, std::vector<std::string>& emitted,
                                    CppDebugInformation debugInformation, const CppBitcodeChunkCallback& onChunk,
                                    std::string& error, std::size_t maxSymbolsPerChunk = 192) const override
    {
        emitted.clear();
        error.clear();
        if (symbols.empty())
        {
            return true;
        }
        const std::size_t chunkLimit = std::max<std::size_t>(1, maxSymbolsPerChunk);
        for (std::size_t begin = 0; begin < symbols.size(); begin += chunkLimit)
        {
            const std::size_t end = std::min(symbols.size(), begin + chunkLimit);
            std::vector<std::string> chunkSymbols(symbols.begin() + static_cast<std::ptrdiff_t>(begin),
                                                  symbols.begin() + static_cast<std::ptrdiff_t>(end));
            std::vector<std::string> chunkEmitted;
            std::vector<std::uint8_t> bitcode;
            {
                std::lock_guard lock(mutex_);
                llvm::LLVMContext llvmContext;
                auto module = emitCppInlineModuleLocked(chunkSymbols, chunkEmitted, debugInformation, llvmContext);
                if (module && !chunkEmitted.empty())
                {
                    serializeModuleToBitcode(*module, bitcode);
                }
            }
            if (bitcode.empty() || chunkEmitted.empty())
            {
                continue;
            }
            if (!onChunk(bitcode, chunkEmitted, error))
            {
                return false;
            }
            emitted.insert(emitted.end(), chunkEmitted.begin(), chunkEmitted.end());
        }
        return true;
    }

    std::unique_ptr<llvm::Module> emitCppInlineModuleLocked(const std::vector<std::string>& symbols,
                                                            std::vector<std::string>& emitted,
                                                            CppDebugInformation debugInformation,
                                                            llvm::LLVMContext& llvmContext) const
    {
        // EN: T10-012. A C++ inline function or inline variable is defined in every translation unit that
        //     uses it, so a library is not required to export it. For each requested symbol whose
        //     definition is inline in this header, Clang emits the definition; weak_odr keeps it through
        //     optimization while the COMDAT still merges it with a copy the library may also carry.
        // ES: T10-012. Una funcion o variable inline de C++ se define en cada unidad de traduccion que la
        //     usa, asi que la biblioteca no tiene por que exportarla. Para cada simbolo pedido cuya
        //     definicion es inline en este encabezado, Clang emite la definicion; weak_odr la conserva al
        //     optimizar y el COMDAT la sigue fusionando con una copia que la biblioteca tambien tenga.
        emitted.clear();
        if (!ast_ || symbols.empty() || !ast_->getASTContext().getLangOpts().CPlusPlus)
        {
            return nullptr;
        }
        std::vector<std::string> mainSymbols;
        std::vector<std::string> macroSymbols;
        std::vector<const AcceptedMacroWrapper*> requestedWrappers;
        if (!acceptedMacroWrapperByExternalSymbol_.empty())
        {
            std::unordered_set<const AcceptedMacroWrapper*> seenWrappers;
            for (const auto& sym : symbols)
            {
                if (const auto found = acceptedMacroWrapperByExternalSymbol_.find(sym);
                    found != acceptedMacroWrapperByExternalSymbol_.end())
                {
                    macroSymbols.push_back(sym);
                    const auto* wrapper = &acceptedMacroWrappers_[found->second];
                    if (seenWrappers.insert(wrapper).second)
                    {
                        requestedWrappers.push_back(wrapper);
                    }
                }
                else
                {
                    mainSymbols.push_back(sym);
                }
            }
        }
        else
        {
            mainSymbols = symbols;
        }
        traceCppEmission("inline definitions of " + inputPath_ + ": " + std::to_string(symbols.size()) + " requested");
        clearEarlierErrorsLocked();
        const auto emissionDiagnostics = diagnostics_.size();
        auto& context = ast_->getASTContext();
        // AB0 I3: this emission generates no thread-safe local statics, so it needs no C runtime startup.
        const ScopedNonThreadsafeStatics nonThreadsafeStatics(context.getLangOpts());
        const std::set<std::string> wanted(mainSymbols.begin(), mainSymbols.end());
        clang::CodeGenOptions codeGenOptions = ast_->getCodeGenOpts();
        if (debugInformation != CppDebugInformation::None)
        {
            codeGenOptions.setDebugInfo(debugInformation == CppDebugInformation::Full
                                            ? llvm::codegenoptions::FullDebugInfo
                                            : llvm::codegenoptions::DebugLineTablesOnly);
            codeGenOptions.EmitCodeView = true;
            codeGenOptions.DebugColumnInfo = true;
        }
        std::unique_ptr<llvm::Module> module;
        if (!mainSymbols.empty())
        {
            module = [&]() -> std::unique_ptr<llvm::Module>
            {
                auto generator = clang::CreateLLVMCodeGen(ast_->getDiagnostics(), "nsc.cpp.inline",
                                                          ast_->getVirtualFileSystemPtr(), ast_->getHeaderSearchOpts(),
                                                          ast_->getPreprocessorOpts(), codeGenOptions, llvmContext);
                if (!generator)
                {
                    return nullptr;
                }
                generator->Initialize(context);
                std::vector<std::pair<clang::GlobalDecl, std::string>> selected;
                std::set<std::string> seen;
                std::map<std::string, llvm::APSInt> inClassConstants;
                // Microsoft names of plain identifiers start with "?name@" and C names are the identifier itself;
                // only declarations with one of those identifiers are mangled, unless an operator or special name is
                // asked.
                std::set<std::string> identifiers;
                bool anyOther = false;
                for (const auto& symbol : mainSymbols)
                {
                    if (symbol.size() > 1 && symbol[0] == '?' && symbol[1] != '?')
                    {
                        identifiers.insert(symbol.substr(1, symbol.find('@') - 1));
                    }
                    else if (!symbol.empty() && symbol[0] != '?')
                    {
                        identifiers.insert(symbol);
                    }
                    else
                    {
                        anyOther = true;
                    }
                }
                const auto consider = [&](clang::GlobalDecl declaration)
                {
                    const auto* named = llvm::cast<clang::NamedDecl>(declaration.getDecl());
                    if (const auto* identifier = named->getIdentifier())
                    {
                        if (!anyOther && !identifiers.contains(identifier->getName().str()))
                        {
                            return;
                        }
                    }
                    const auto name = generator->GetMangledName(declaration).str();
                    if (wanted.contains(name) && seen.insert(name).second)
                    {
                        selected.emplace_back(declaration, name);
                    }
                };
                // EN: T15-014. The definitions with vague or internal linkage of this translation unit (inline
                // functions,
                //     template instantiations, inline and internal variables) are offered to the code generator after
                //     the requested ones. Clang defers them and emits only those the emitted bodies reach, as when it
                //     compiles the whole unit; otherwise an inline function of the standard library that calls another
                //     (`std::current_exception`, `std::swap<int*>`) would leave it undefined.
                // ES: T15-014. Las definiciones con enlace vago o interno de esta unidad (funciones inline,
                //     instanciaciones de plantilla, variables inline e internas) se ofrecen al generador de codigo
                //     despues de las pedidas. Clang las difiere y emite solo las que alcanzan los cuerpos emitidos,
                //     como cuando compila la unidad entera; si no, una funcion inline de la biblioteca estandar que
                //     llama a otra
                //     (`std::current_exception`, `std::swap<int*>`) la dejaria sin definir.
                std::vector<clang::Decl*> closure;
                std::vector<clang::VarDecl*> dynamicVars;
                const auto offer = [&](const clang::Decl* declaration)
                {
                    if (const auto* function = llvm::dyn_cast<clang::FunctionDecl>(declaration))
                    {
                        const auto* definition = function->getDefinition();
                        if (definition != function || !definition->doesThisDeclarationHaveABody() ||
                            definition->isDependentContext() || definition->isDeleted() ||
                            definition->isInvalidDecl() || definition->hasAttr<clang::DLLImportAttr>() ||
                            definition->getTemplatedKind() == clang::FunctionDecl::TK_FunctionTemplate)
                        {
                            return;
                        }
                        if (definition->isInlined() || !definition->isExternallyVisible() ||
                            definition->isTemplateInstantiation())
                        {
                            closure.push_back(const_cast<clang::FunctionDecl*>(definition));
                        }
                    }
                    else if (const auto* variable = llvm::dyn_cast<clang::VarDecl>(declaration))
                    {
                        if (!variable->isThisDeclarationADefinition() || variable->isTemplated() ||
                            variable->getType()->isDependentType() || variable->isInvalidDecl() ||
                            variable->hasAttr<clang::DLLImportAttr>() || variable->isLocalVarDeclOrParm())
                        {
                            return;
                        }
                        if (variable->isInline() || !variable->isExternallyVisible() ||
                            variable->getTemplateSpecializationKind() == clang::TSK_ImplicitInstantiation)
                        {
                            if (varHasDynamicInitOrDestruction(*variable, context))
                            {
                                dynamicVars.push_back(const_cast<clang::VarDecl*>(variable));
                            }
                            else
                            {
                                closure.push_back(const_cast<clang::VarDecl*>(variable));
                            }
                        }
                    }
                };
                std::function<void(const clang::DeclContext&)> visit = [&](const clang::DeclContext& scope)
                {
                    for (const auto* declaration : scope.decls())
                    {
                        // EN: Item 9.5. A friend function defined in its class is an inline function of the enclosing
                        //     namespace; it is emitted like any other inline definition.
                        // ES: Item 9.5. Una funcion friend definida en su clase es una funcion inline del namespace que
                        // la
                        //     rodea; se emite como cualquier otra definicion inline.
                        if (const auto* friendDeclaration = llvm::dyn_cast<clang::FriendDecl>(declaration))
                        {
                            if (const auto* function =
                                    llvm::dyn_cast_or_null<clang::FunctionDecl>(friendDeclaration->getFriendDecl());
                                function && function->doesThisDeclarationHaveABody() &&
                                !function->isDependentContext() && function->isInlined() &&
                                function->isExternallyVisible())
                            {
                                offer(function);
                                consider(clang::GlobalDecl(function));
                            }
                        }
                        offer(declaration);
                        if (const auto* function = llvm::dyn_cast<clang::FunctionDecl>(declaration))
                        {
                            // EN: T11-007. A constructor or destructor defined in the class, or defaulted on its first
                            //     declaration, is inline too: Clang emits its complete-object (MS: base) variant.
                            // ES: T11-007. Un constructor o destructor definido en la clase, o por defecto en su
                            // primera
                            //     declaracion, tambien es inline: Clang emite su variante de objeto completo (MS:
                            //     base).
                            const auto* definition = function->getDefinition();
                            const auto* ctor = llvm::dyn_cast_or_null<clang::CXXConstructorDecl>(definition);
                            const auto* dtor = llvm::dyn_cast_or_null<clang::CXXDestructorDecl>(definition);
                            // Item 15.6 / SI2: an internal definition (`static inline`, including a function template
                            //     specialization) is emitted too. / Tambien una definicion interna (incluida
                            //     especializacion).
                            const bool internalDefinition =
                                definition == function && definition->hasBody() && !definition->isExternallyVisible() &&
                                !ctor && !dtor && !definition->isDependentContext() &&
                                (definition->getTemplatedKind() == clang::FunctionDecl::TK_NonTemplate ||
                                 definition->getTemplatedKind() ==
                                     clang::FunctionDecl::TK_FunctionTemplateSpecialization);
                            if (internalDefinition)
                            {
                                consider(clang::GlobalDecl(definition));
                            }
                            else if (definition == function && definition->isInlined() &&
                                     (definition->hasBody() ||
                                      ((ctor || dtor) && definition->isExplicitlyDefaulted())) &&
                                     !definition->isDependentContext() && !definition->isDeleted() &&
                                     !definition->hasAttr<clang::DLLImportAttr>() &&
                                     definition->getTemplatedKind() == clang::FunctionDecl::TK_NonTemplate &&
                                     definition->isExternallyVisible())
                            {
                                if (ctor)
                                {
                                    consider(clang::GlobalDecl(ctor, clang::Ctor_Complete));
                                }
                                else if (dtor)
                                {
                                    consider(clang::GlobalDecl(dtor, context.getTargetInfo().getCXXABI().isMicrosoft()
                                                                         ? clang::Dtor_Base
                                                                         : clang::Dtor_Complete));
                                }
                                else
                                {
                                    consider(clang::GlobalDecl(definition));
                                }
                            }
                            // EN: T13-011. A member of a class template specialization, or a function template
                            //     specialization, has vague linkage like an inline function; Sema instantiates its
                            //     definition below. An explicit instantiation declaration leaves it to the library.
                            // ES: T13-011. Un miembro de una especializacion de plantilla de clase, o una
                            //     especializacion de plantilla de funcion, tiene enlace vago como una funcion inline;
                            //     Sema instancia su definicion abajo. Una declaracion de instanciacion explicita la
                            //     deja a la biblioteca.
                            else if ((function->getTemplatedKind() == clang::FunctionDecl::TK_MemberSpecialization ||
                                      function->getTemplatedKind() ==
                                          clang::FunctionDecl::TK_FunctionTemplateSpecialization) &&
                                     !function->isDependentContext() && !function->isDeleted() &&
                                     !function->hasAttr<clang::DLLImportAttr>() && function->isExternallyVisible() &&
                                     function->getTemplateSpecializationKind() !=
                                         clang::TSK_ExplicitInstantiationDeclaration &&
                                     (function->getDefinition() || function->isImplicitlyInstantiable() ||
                                      function->isDefaulted()))
                            {
                                const auto* member = function->getDefinition() ? function->getDefinition() : function;
                                if (const auto* memberCtor = llvm::dyn_cast<clang::CXXConstructorDecl>(member))
                                {
                                    consider(clang::GlobalDecl(memberCtor, clang::Ctor_Complete));
                                }
                                else if (const auto* memberDtor = llvm::dyn_cast<clang::CXXDestructorDecl>(member))
                                {
                                    consider(
                                        clang::GlobalDecl(memberDtor, context.getTargetInfo().getCXXABI().isMicrosoft()
                                                                          ? clang::Dtor_Base
                                                                          : clang::Dtor_Complete));
                                }
                                else
                                {
                                    consider(clang::GlobalDecl(member));
                                }
                            }
                        }
                        else if (const auto* variable = llvm::dyn_cast<clang::VarDecl>(declaration))
                        {
                            if (variable->isInline() && variable->isThisDeclarationADefinition() &&
                                !variable->getType()->isDependentType() && variable->isExternallyVisible() &&
                                !variable->hasAttr<clang::DLLImportAttr>() && variable->hasInit())
                            {
                                consider(clang::GlobalDecl(variable));
                            }
                            // EN: Item 9.7. A `static const` integral member initialized in its class
                            //     (`static const int kSize = 40;`) has no definition unless some translation unit
                            //     writes one; NSC defines it as weak_odr with the constant Clang evaluates.
                            // ES: Item 9.7. Un miembro `static const` entero inicializado en su clase no tiene
                            // definicion si
                            //     ninguna unidad la escribe; NSC lo define como weak_odr con la constante que evalua
                            //     Clang.
                            else if (variable->isStaticDataMember() && !variable->isInline() &&
                                     !variable->getType()->isDependentType() &&
                                     variable->getType().isConstQualified() &&
                                     variable->getType()->isIntegralOrEnumerationType() && variable->getInit() &&
                                     variable->isExternallyVisible() && !variable->hasAttr<clang::DLLImportAttr>() &&
                                     !variable->getDefinition())
                            {
                                if (const auto* evaluated = variable->evaluateValue(); evaluated && evaluated->isInt())
                                {
                                    const auto before = selected.size();
                                    consider(clang::GlobalDecl(variable));
                                    if (selected.size() != before)
                                    {
                                        inClassConstants.emplace(selected.back().second, evaluated->getInt());
                                    }
                                }
                            }
                            // EN: T13-021. A static data member of a class template specialization has vague linkage;
                            // Sema
                            //     instantiates its definition below.
                            // ES: T13-021. Un miembro de datos static de una especializacion tiene enlace vago; Sema
                            //     instancia su definicion abajo.
                            else if (variable->isStaticDataMember() &&
                                     variable->getTemplateSpecializationKind() == clang::TSK_ImplicitInstantiation &&
                                     !variable->getType()->isDependentType() && variable->isExternallyVisible() &&
                                     !variable->hasAttr<clang::DLLImportAttr>())
                            {
                                consider(clang::GlobalDecl(variable));
                            }
                        }
                        if (const auto* nested = llvm::dyn_cast<clang::DeclContext>(declaration))
                        {
                            if (llvm::isa<clang::NamespaceDecl>(declaration) ||
                                llvm::isa<clang::LinkageSpecDecl>(declaration) ||
                                llvm::isa<clang::ExportDecl>(declaration))
                            {
                                visit(*nested);
                            }
                            else if (const auto* record = llvm::dyn_cast<clang::CXXRecordDecl>(declaration))
                            {
                                if (record->isThisDeclarationADefinition() && !record->isDependentContext())
                                {
                                    visit(*nested);
                                }
                            }
                        }
                        // T13-011: the instantiated specializations of a class template.
                        // T13-011: las especializaciones instanciadas de una plantilla de clase.
                        if (const auto* classTemplate = llvm::dyn_cast<clang::ClassTemplateDecl>(declaration))
                        {
                            for (const auto* specialization : classTemplate->specializations())
                            {
                                if (specialization->isCompleteDefinition() && !specialization->isInvalidDecl())
                                {
                                    visit(*specialization);
                                }
                            }
                        }
                        // T13-005: the specializations of a function template. / las de una plantilla de funcion.
                        if (const auto* functionTemplate = llvm::dyn_cast<clang::FunctionTemplateDecl>(declaration))
                        {
                            for (const auto* specialization : functionTemplate->specializations())
                            {
                                offer(specialization);
                                // T6 / SI2: a constructor template specialization is emitted as its complete-object
                                //     constructor, the symbol its import names; internal `static inline` function
                                //     template specializations (`BaryEval`) are emitted too. / Como su constructor de
                                //     objeto completo; tambien especializaciones internas `static inline`.
                                if (!specialization->isInvalidDecl() && !specialization->isDependentContext() &&
                                    (specialization->isExternallyVisible() ||
                                     (!llvm::isa<clang::CXXConstructorDecl>(specialization) &&
                                      !llvm::isa<clang::CXXDestructorDecl>(specialization) &&
                                      (specialization->hasBody() || specialization->isImplicitlyInstantiable()))) &&
                                    specialization->getTemplateSpecializationKind() !=
                                        clang::TSK_ExplicitInstantiationDeclaration)
                                {
                                    if (const auto* constructor =
                                            llvm::dyn_cast<clang::CXXConstructorDecl>(specialization))
                                    {
                                        consider(clang::GlobalDecl(constructor, clang::Ctor_Complete));
                                    }
                                    else
                                    {
                                        consider(clang::GlobalDecl(specialization));
                                    }
                                }
                            }
                        }
                    }
                };
                visit(*context.getTranslationUnitDecl());
                if (selected.empty())
                {
                    return nullptr;
                }
                // EN: T13-011. Sema instantiates the definition of each selected template member, and the definitions
                //     those bodies use, before the code generator sees them.
                // ES: T13-011. Sema instancia la definicion de cada miembro de plantilla elegido, y las que usan sus
                //     cuerpos, antes de que las vea el generador de codigo.
                if (ast_->hasSema())
                {
                    auto& sema = postParseSema();
                    bool instantiated = false;
                    // EN: X2. Each member is instantiated on its own: a member C++ never instantiates unless it is used
                    //     (`reverse_iterator<list::iterator>::operator[]`) fails to instantiate, and that error must
                    //     not discard the whole module; such a member is left out (it is not called) and the error
                    //     count reset.
                    // ES: X2. Cada miembro se instancia por separado: un miembro que C++ nunca instancia si no se usa
                    // falla
                    //     al instanciarse, y ese error no debe descartar el modulo entero; ese miembro queda fuera.
                    auto& engine = sema.getDiagnostics();
                    std::set<const clang::Decl*> failed;
                    for (const auto& [declaration, name] : selected)
                    {
                        if (auto* function =
                                llvm::dyn_cast<clang::FunctionDecl>(const_cast<clang::Decl*>(declaration.getDecl()));
                            function && !function->getDefinition() && function->isImplicitlyInstantiable())
                        {
                            const auto errorsBefore = engine.getNumErrors();
                            const auto diagnosticsBefore = diagnostics_.size();
                            traceCppEmission("instantiate " + name);
                            sema.InstantiateFunctionDefinition(function->getLocation(), function, true, false, true);
                            sema.PerformPendingInstantiations();
                            if (engine.getNumErrors() > errorsBefore)
                            {
                                function->setInvalidDecl();
                                failed.insert(function);
                                // SE1: what Clang reported is kept, so that a program that needs this definition is
                                // told
                                //     why it has none.
                                recordInstantiationFailureLocked(
                                    name, *function, describeErrorsSinceLocked(diagnosticsBefore),
                                    "Clang counted an error while instantiating it but kept no diagnostic text");
                                if (errorsBefore == 0)
                                {
                                    engine.Reset(/*soft=*/true);
                                }
                            }
                        }
                        else if (auto* variable =
                                     llvm::dyn_cast<clang::VarDecl>(const_cast<clang::Decl*>(declaration.getDecl()));
                                 variable && variable->isStaticDataMember() &&
                                 variable->getTemplateSpecializationKind() == clang::TSK_ImplicitInstantiation)
                        {
                            traceCppEmission("instantiate variable " + name);
                            sema.InstantiateVariableDefinition(variable->getLocation(), variable, true, false, true);
                            instantiated = true;
                        }
                    }
                    traceCppEmission("pending instantiations");
                    if (instantiated)
                    {
                        sema.PerformPendingInstantiations();
                    }
                    std::erase_if(selected,
                                  [&](const auto& entry)
                                  {
                                      return failed.contains(entry.first.getDecl());
                                  });
                    if (selected.empty())
                    {
                        return nullptr;
                    }
                }
                for (auto& [declaration, name] : selected)
                {
                    auto* decl = const_cast<clang::Decl*>(declaration.getDecl());
                    traceCppEmission("emit " + name);
                    // A special member defaulted on its first declaration has no body until Sema defines it.
                    if (auto* method = llvm::dyn_cast<clang::CXXMethodDecl>(decl);
                        method && method->isExplicitlyDefaulted() && !method->doesThisDeclarationHaveABody() &&
                        ast_->hasSema())
                    {
                        auto& sema = postParseSema();
                        if (auto* dtor = llvm::dyn_cast<clang::CXXDestructorDecl>(method))
                        {
                            sema.DefineImplicitDestructor(dtor->getLocation(), dtor);
                        }
                        else if (auto* ctor = llvm::dyn_cast<clang::CXXConstructorDecl>(method))
                        {
                            if (ctor->isDefaultConstructor())
                            {
                                sema.DefineImplicitDefaultConstructor(ctor->getLocation(), ctor);
                            }
                            else if (ctor->isCopyConstructor())
                            {
                                sema.DefineImplicitCopyConstructor(ctor->getLocation(), ctor);
                            }
                            else if (ctor->isMoveConstructor())
                            {
                                sema.DefineImplicitMoveConstructor(ctor->getLocation(), ctor);
                            }
                        }
                        sema.PerformPendingInstantiations();
                        if (method->isInvalidDecl() || !method->doesThisDeclarationHaveABody())
                        {
                            continue;
                        }
                    }
                    if (!generator->HandleTopLevelDecl(clang::DeclGroupRef(decl)))
                    {
                        return nullptr;
                    }
                    if (!generator->GetAddrOfGlobal(declaration, false))
                    {
                        recordModuleFailureLocked(
                            selected, emissionDiagnostics,
                            "Clang's code generator could not form the address of one of the requested definitions");
                        return nullptr;
                    }
                }
                // T15-014: the deferred definitions the emitted bodies may reach, collected after Sema instantiated the
                //     requested members and what their bodies use. / Las definiciones diferidas que pueden alcanzar los
                //     cuerpos emitidos, reunidas despues de que Sema instancio los miembros pedidos y lo que usan.
                std::vector<std::pair<clang::VarDecl*, std::string>> deferredDynamicVars;
                {
                    closure.clear();
                    dynamicVars.clear();
                    // AB0 S4 (T096): the walk that was here (scopes, function template specializations, complete class
                    //     template specializations, namespaces, linkage specifications, export declarations, defined
                    //     non-dependent records) is CppVagueLinkageIndex::memberClosureVisitSequence, kept by the
                    //     session while the AST does not change; `offer` applies the same selection to the same
                    //     sequence.
                    for (const auto* declaration : vagueLinkageIndexLocked().memberClosureVisitSequence())
                    {
                        offer(declaration);
                    }
                    std::set<const clang::Decl*> streamed;
                    for (const auto& [declaration, name] : selected)
                    {
                        streamed.insert(declaration.getDecl());
                    }
                    traceCppEmission("closure of " + std::to_string(closure.size()) + " deferred definitions");
                    for (auto* decl : closure)
                    {
                        if (!streamed.insert(decl).second)
                        {
                            continue;
                        }
                        if (cppEmissionTraced())
                        {
                            traceCppEmission("defer " + declarationNameForDiagnostic(*decl));
                        }
                        if (!generator->HandleTopLevelDecl(clang::DeclGroupRef(decl)))
                        {
                            return nullptr;
                        }
                    }
                    for (auto* var : dynamicVars)
                    {
                        if (!streamed.insert(var).second)
                        {
                            continue;
                        }
                        deferredDynamicVars.emplace_back(var, generator->GetMangledName(clang::GlobalDecl(var)).str());
                    }
                }
                // EN: X2. The specializations of function templates that are never defined (std's
                // `_Returns_exactly<T>()`,
                //     named only in unevaluated contexts) have no definition anywhere; an emitted body calling one (the
                //     defaulted `_List_node()`, which C++ never uses) could not link, so it, and what calls it, stays a
                //     declaration. Every member is requested whether used or not; such a member cannot be used.
                // ES: X2. Las especializaciones de plantillas de funcion nunca definidas no tienen definicion; un
                // cuerpo
                //     emitido que llama a una (que C++ nunca usa) queda como declaracion, y tambien lo que lo llama.
                std::set<std::string> undefinable;
                // SE1: the declaration behind each such specialization, to explain a requested definition left out for
                // it.
                std::map<std::string, std::string> undefinableDeclarations;
                {
                    // AB0 T201: the scopes of this walk (translation unit, namespaces, linkage specifications, export
                    //     declarations) come from the session's CppVagueLinkageIndex, which keeps the function
                    //     templates in walk order while the AST does not change; the specializations are still read
                    //     here, live (the recursive `scan` over the same scopes that was here walked the whole unit
                    //     once per chunk).
                    for (const auto* listed : vagueLinkageIndexLocked().namespaceFunctionTemplates())
                    {
                        const auto* functionTemplate = llvm::cast<clang::FunctionTemplateDecl>(listed);
                        if (functionTemplate->getTemplatedDecl()->isDefined())
                        {
                            continue;
                        }
                        for (const auto* specialization : functionTemplate->specializations())
                        {
                            if (!specialization->isDefined() && !specialization->isDependentContext())
                            {
                                const auto mangled = generator->GetMangledName(clang::GlobalDecl(specialization)).str();
                                undefinable.insert(mangled);
                                undefinableDeclarations.emplace(mangled, declarationNameForDiagnostic(*specialization));
                            }
                        }
                    }
                }
                traceCppEmission("generate the translation unit");
                generator->HandleTranslationUnit(context);
                auto emittedModule = generator->ReleaseModule();
                // AB0 I3: only emit dynamic-init / non-trivial-dtor closure variables that the emitted module actually
                //     references as undefined globals, avoiding spurious `.CRT$XCU` initializers (such as Bullet's
                //     `btInfinityMask`) in unrelated objects.
                if (emittedModule && !deferredDynamicVars.empty())
                {
                    std::vector<clang::VarDecl*> neededDynamicVars;
                    for (const auto& [var, mangled] : deferredDynamicVars)
                    {
                        if (auto* global = emittedModule->getGlobalVariable(mangled, true);
                            global && global->isDeclaration())
                        {
                            neededDynamicVars.push_back(var);
                        }
                    }
                    if (!neededDynamicVars.empty())
                    {
                        auto retryGenerator = clang::CreateLLVMCodeGen(
                            ast_->getDiagnostics(), "nsc.cpp.inline", ast_->getVirtualFileSystemPtr(),
                            ast_->getHeaderSearchOpts(), ast_->getPreprocessorOpts(), codeGenOptions, llvmContext);
                        if (!retryGenerator)
                        {
                            return nullptr;
                        }
                        retryGenerator->Initialize(context);
                        std::set<const clang::Decl*> retryStreamed;
                        for (auto& [declaration, name] : selected)
                        {
                            auto* decl = const_cast<clang::Decl*>(declaration.getDecl());
                            if (auto* method = llvm::dyn_cast<clang::CXXMethodDecl>(decl);
                                method && method->isExplicitlyDefaulted() && !method->doesThisDeclarationHaveABody())
                            {
                                continue;
                            }
                            retryStreamed.insert(decl);
                            if (!retryGenerator->HandleTopLevelDecl(clang::DeclGroupRef(decl)))
                            {
                                return nullptr;
                            }
                            if (!retryGenerator->GetAddrOfGlobal(declaration, false))
                            {
                                return nullptr;
                            }
                        }
                        for (auto* decl : closure)
                        {
                            if (!retryStreamed.insert(decl).second)
                            {
                                continue;
                            }
                            if (!retryGenerator->HandleTopLevelDecl(clang::DeclGroupRef(decl)))
                            {
                                return nullptr;
                            }
                        }
                        for (auto* var : neededDynamicVars)
                        {
                            if (!retryStreamed.insert(var).second)
                            {
                                continue;
                            }
                            if (!retryGenerator->HandleTopLevelDecl(clang::DeclGroupRef(var)))
                            {
                                return nullptr;
                            }
                        }
                        retryGenerator->HandleTranslationUnit(context);
                        emittedModule = retryGenerator->ReleaseModule();
                    }
                }
                traceCppEmission("translation unit generated");
                if (!emittedModule)
                {
                    recordModuleFailureLocked(selected, emissionDiagnostics,
                                              "Clang's code generator discarded the module without a diagnostic");
                    return nullptr;
                }
                // SE1: for each definition left out below, the callee that made it unlinkable.
                std::map<std::string, std::string> unlinkableCallee;
                for (bool changed = !undefinable.empty(); changed;)
                {
                    changed = false;
                    for (auto& function : *emittedModule)
                    {
                        if (function.isDeclaration())
                        {
                            continue;
                        }
                        std::string unlinkable;
                        for (auto& block : function)
                        {
                            for (auto& instruction : block)
                            {
                                if (const auto* call = llvm::dyn_cast<llvm::CallBase>(&instruction))
                                {
                                    if (const auto* callee = call->getCalledFunction();
                                        unlinkable.empty() && callee && callee->isDeclaration() &&
                                        undefinable.contains(callee->getName().str()))
                                    {
                                        unlinkable = callee->getName().str();
                                    }
                                }
                            }
                        }
                        if (unlinkable.empty())
                        {
                            continue;
                        }
                        unlinkableCallee.emplace(function.getName().str(), unlinkable);
                        undefinable.insert(function.getName().str());
                        function.deleteBody();
                        function.setComdat(nullptr);
                        changed = true;
                    }
                }
                // Item 9.7: the definitions of in-class `static const` members. / Las definiciones de miembros en
                // clase.
                for (const auto& [name, constant] : inClassConstants)
                {
                    if (auto* variable = emittedModule->getGlobalVariable(name, true);
                        variable && variable->isDeclaration())
                    {
                        auto* type = llvm::dyn_cast<llvm::IntegerType>(variable->getValueType());
                        if (!type)
                        {
                            continue;
                        }
                        variable->setInitializer(
                            llvm::ConstantInt::get(type, constant.extOrTrunc(type->getBitWidth())));
                        variable->setConstant(true);
                        variable->setLinkage(llvm::GlobalValue::WeakODRLinkage);
                        variable->setComdat(emittedModule->getOrInsertComdat(name));
                    }
                }
                bool anyMainEmitted = false;
                for (const auto& [declaration, name] : selected)
                {
                    auto* value = emittedModule->getNamedValue(name);
                    auto* global = value ? llvm::dyn_cast<llvm::GlobalObject>(value) : nullptr;
                    // SE1: a requested definition left out because it reaches a function template specialization that
                    // has
                    //     no definition. The chain of calls goes down to that specialization.
                    if (unlinkableCallee.contains(name))
                    {
                        std::vector<std::string> chain;
                        std::string current = name;
                        while (unlinkableCallee.contains(current) && chain.size() < 64)
                        {
                            current = unlinkableCallee.at(current);
                            if (unlinkableCallee.contains(current))
                            {
                                chain.push_back("it calls '" + llvm::demangle(current) + "'");
                            }
                        }
                        const auto leaf = undefinableDeclarations.find(current);
                        chain.push_back(
                            "it reaches '" +
                            (leaf != undefinableDeclarations.end() ? leaf->second : llvm::demangle(current)) +
                            "', a specialization of a function template that the header declares but never defines");
                        recordInstantiationFailureLocked(name, *declaration.getDecl(), std::move(chain), "");
                        continue;
                    }
                    if (!global || global->isDeclaration() || global->hasAvailableExternallyLinkage())
                    {
                        continue;
                    }
                    if (global->hasLinkOnceODRLinkage())
                    {
                        global->setLinkage(llvm::GlobalValue::WeakODRLinkage);
                    }
                    // Item 15.6: an internal definition becomes a weak_odr one the program can link. / Una definicion
                    // interna
                    //     pasa a weak_odr para que el programa la enlace.
                    if (global->hasLocalLinkage())
                    {
                        global->setLinkage(llvm::GlobalValue::WeakODRLinkage);
                        global->setVisibility(llvm::GlobalValue::DefaultVisibility);
                        global->setComdat(emittedModule->getOrInsertComdat(name));
                    }
                    emitted.push_back(name);
                    anyMainEmitted = true;
                }
                if (!anyMainEmitted)
                {
                    return nullptr;
                }
                std::string verifierMessage;
                llvm::raw_string_ostream verifierStream(verifierMessage);
                if (llvm::verifyModule(*emittedModule, &verifierStream))
                {
                    emitted.clear();
                    recordModuleFailureLocked(selected, diagnostics_.size(),
                                              "the module Clang generated does not pass the LLVM verifier: " +
                                                  verifierMessage);
                    return nullptr;
                }
                return emittedModule;
            }();
        }
        if (!requestedWrappers.empty())
        {
            std::string macroCode = source_ + "\n";
            std::unordered_set<std::string_view> wantedWrapperNames;
            for (const auto* wrapper : requestedWrappers)
            {
                macroCode += wrapper->snippet;
                wantedWrapperNames.insert(wrapper->wrapperName);
            }
            {
                macroWrapperDiagnostics_.clear();
                noteSnippetSiteLocked("macro-wrappers"); // AB0 S6 (T107)
                // AB0 V1: over the .pch of the probes when it is ready (runSourceProbeLocked).
                auto macroUnit = runSourceProbeLocked(macroCode, detail::buildClangInvocationArguments(options_),
                                                      &macroWrapperConsumer_, &macroWrapperDiagnostics_);
                if (macroUnit && !macroUnit->getDiagnostics().hasErrorOccurred())
                {
                    auto& macroContext = macroUnit->getASTContext();
                    clang::CodeGenOptions macroCodeGenOptions = macroUnit->getCodeGenOpts();
                    if (debugInformation != CppDebugInformation::None)
                    {
                        macroCodeGenOptions.setDebugInfo(debugInformation == CppDebugInformation::Full
                                                             ? llvm::codegenoptions::FullDebugInfo
                                                             : llvm::codegenoptions::DebugLineTablesOnly);
                        macroCodeGenOptions.EmitCodeView = true;
                        macroCodeGenOptions.DebugColumnInfo = true;
                    }
                    auto macroGenerator =
                        clang::CreateLLVMCodeGen(macroUnit->getDiagnostics(), "nsc.cpp.macro.inline",
                                                 macroUnit->getVirtualFileSystemPtr(), macroUnit->getHeaderSearchOpts(),
                                                 macroUnit->getPreprocessorOpts(), macroCodeGenOptions, llvmContext);
                    if (macroGenerator)
                    {
                        macroGenerator->Initialize(macroContext);
                        std::vector<std::pair<const clang::FunctionDecl*, std::string>> macroSelected;
                        // AB0 S4 (T099): the macro unit's declarations from an index of that unit, reused by the
                        //     offer below; same order, same selection.
                        CppVagueLinkageIndex macroIndex;
                        macroIndex.refresh(macroContext, 0);
                        for (const auto* declaration : macroIndex.topLevelDeclarations())
                        {
                            const auto* function = llvm::dyn_cast<clang::FunctionDecl>(declaration);
                            if (!function || !function->getIdentifier() || !function->hasBody())
                            {
                                continue;
                            }
                            const auto rawName = function->getName();
                            if (!wantedWrapperNames.contains(std::string_view(rawName.data(), rawName.size())))
                            {
                                continue;
                            }
                            const auto mangled = macroGenerator->GetMangledName(clang::GlobalDecl(function)).str();
                            macroSelected.emplace_back(function, mangled);
                            macroGenerator->HandleTopLevelDecl(
                                clang::DeclGroupRef(const_cast<clang::FunctionDecl*>(function)));
                            macroGenerator->GetAddrOfGlobal(clang::GlobalDecl(function), false);
                        }
                        if (!macroSelected.empty())
                        {
                            macroIndex.refresh(macroContext, 0);
                            offerVagueLinkageDefinitions(*macroGenerator, macroContext, nullptr, &macroIndex);
                            macroGenerator->HandleTranslationUnit(macroContext);
                            if (auto macroModule = macroGenerator->ReleaseModule())
                            {
                                bool anyMacroEmitted = false;
                                for (const auto& [fn, name] : macroSelected)
                                {
                                    (void)fn;
                                    auto* value = macroModule->getNamedValue(name);
                                    auto* global = value ? llvm::dyn_cast<llvm::GlobalObject>(value) : nullptr;
                                    if (!global || global->isDeclaration() || global->hasAvailableExternallyLinkage())
                                    {
                                        continue;
                                    }
                                    if (global->hasLinkOnceODRLinkage() || global->hasLocalLinkage())
                                    {
                                        global->setLinkage(llvm::GlobalValue::WeakODRLinkage);
                                        global->setVisibility(llvm::GlobalValue::DefaultVisibility);
                                        global->setComdat(macroModule->getOrInsertComdat(name));
                                    }
                                    emitted.push_back(name);
                                    anyMacroEmitted = true;
                                }
                                if (anyMacroEmitted)
                                {
                                    if (!module)
                                    {
                                        module = std::move(macroModule);
                                    }
                                    else if (llvm::Linker::linkModules(*module, std::move(macroModule)))
                                    {
                                        emitted.clear();
                                        return nullptr;
                                    }
                                }
                            }
                        }
                    }
                }
            }
        }
        if (!module || emitted.empty())
        {
            return nullptr;
        }
        return module;
    }

    std::optional<std::string> emitCTranslationUnitIR() const override
    {
        std::lock_guard lock(mutex_);
        if (!ast_ || ast_->getASTContext().getLangOpts().CPlusPlus)
        {
            return std::nullopt;
        }
        auto& context = ast_->getASTContext();
        llvm::LLVMContext llvmContext;
        clearEarlierErrorsLocked(); // SE1
        auto generator = clang::CreateLLVMCodeGen(ast_->getDiagnostics(), "nsc.c.implementation",
                                                  ast_->getVirtualFileSystemPtr(), ast_->getHeaderSearchOpts(),
                                                  ast_->getPreprocessorOpts(), ast_->getCodeGenOpts(), llvmContext);
        if (!generator)
        {
            return std::nullopt;
        }
        generator->Initialize(context);
        const auto& sources = ast_->getSourceManager();
        // AB0 S4 (T099): the top-level declarations from the session index, in order.
        for (auto* declaration : vagueLinkageIndexLocked().topLevelDeclarations())
        {
            // Only the library's own definitions: system headers and NSC's synthetic helpers stay out.
            // Solo las definiciones de la biblioteca: los encabezados de sistema y los auxiliares de NSC quedan fuera.
            // EN: L-016. A system header's `static inline` function (the SSE intrinsics of <emmintrin.h> that stb_image
            //     calls) is still handed over: the generator defers internal and inline definitions and emits only the
            //     ones the library's bodies reach. External definitions of system headers stay out.
            // ES: L-016. Una funcion `static inline` de un encabezado de sistema (los intrinsecos SSE de <emmintrin.h>
            //     que llama stb_image) se entrega igual: el generador difiere las definiciones internas e inline y
            //     emite solo las que alcanzan los cuerpos de la biblioteca. Las definiciones externas del sistema
            //     quedan fuera.
            if (sources.isInSystemHeader(declaration->getLocation()))
            {
                const auto* function = llvm::dyn_cast<clang::FunctionDecl>(declaration);
                if (!function || !function->doesThisDeclarationHaveABody() ||
                    (function->isExternallyVisible() && !function->isInlined()))
                {
                    continue;
                }
            }
            if (const auto* named = llvm::dyn_cast<clang::NamedDecl>(declaration);
                named && named->getIdentifier() && named->getName().starts_with("__nsc_"))
            {
                continue;
            }
            if (!generator->HandleTopLevelDecl(clang::DeclGroupRef(declaration)))
            {
                return std::nullopt;
            }
        }
        // EN: L-016. A C tentative definition (a file-scope object without initializer, such as stb_image's
        //     `static STBI_THREAD_LOCAL const char *stbi__g_failure_reason;`) is defined only when the translation
        //     unit ends: Sema hands it to the code generator through CompleteTentativeDefinition. The declarations
        //     here reach the generator directly, so that step is done here, once per acting definition; without it
        //     the objects stayed undefined at link time.
        // ES: L-016. Una definicion tentativa C (un objeto de ambito de archivo sin inicializador, como
        //     `static STBI_THREAD_LOCAL const char *stbi__g_failure_reason;` de stb_image) solo se define al terminar
        //     la unidad: Sema la entrega al generador con CompleteTentativeDefinition. Aqui las declaraciones llegan
        //     directo al generador, asi que ese paso se hace aqui, una vez por definicion efectiva; sin el, los
        //     objetos quedaban sin definir al enlazar.
        std::set<const clang::VarDecl*> tentative;
        // AB0 S4 (T099): from the session index again (refreshed: the generator may have changed the AST).
        for (auto* declaration : vagueLinkageIndexLocked().topLevelDeclarations())
        {
            if (auto* variable = llvm::dyn_cast<clang::VarDecl>(declaration);
                variable && !sources.isInSystemHeader(variable->getLocation()) && variable->isFileVarDecl() &&
                !variable->getDefinition())
            {
                if (auto* acting = variable->getActingDefinition(); acting && tentative.insert(acting).second)
                {
                    generator->CompleteTentativeDefinition(acting);
                }
            }
        }
        generator->HandleTranslationUnit(context);
        auto module = generator->ReleaseModule();
        if (!module || llvm::verifyModule(*module, &llvm::errs()))
        {
            return std::nullopt;
        }
        std::string ir;
        llvm::raw_string_ostream stream(ir);
        module->print(stream, nullptr);
        return ir;
    }

    std::optional<std::string> emitCStaticInlineIR(const std::vector<CppCInlineIRExport>& requests,
                                                   const std::vector<CppCInlineIRExport>& globals) const override
    {
        std::lock_guard lock(mutex_);
        if (!ast_ || (requests.empty() && globals.empty()) || ast_->getASTContext().getLangOpts().CPlusPlus)
        {
            return std::nullopt;
        }
        std::unique_ptr<clang::ASTUnit> macroUnit;
        bool needsMacroUnit = false;
        if (!acceptedMacroWrapperNames_.empty())
        {
            for (const auto& request : requests)
            {
                if (acceptedMacroWrapperNames_.contains(request.name))
                {
                    needsMacroUnit = true;
                    break;
                }
            }
        }
        if (needsMacroUnit)
        {
            std::unordered_set<std::string_view> requestedNames;
            for (const auto& request : requests)
            {
                requestedNames.insert(request.name);
            }
            std::string code = source_ + "\n";
            for (const auto& wrapper : acceptedMacroWrappers_)
            {
                if (requestedNames.contains(wrapper.wrapperName))
                {
                    code += wrapper.snippet;
                }
            }
            macroWrapperDiagnostics_.clear();
            noteSnippetSiteLocked("macro-batches"); // AB0 S6 (T108)
            // AB0 V1: over the .pch of the probes when it is ready (runSourceProbeLocked).
            macroUnit = runSourceProbeLocked(code, detail::buildClangInvocationArguments(options_),
                                             &macroWrapperConsumer_, &macroWrapperDiagnostics_);
            if (!macroUnit || macroUnit->getDiagnostics().hasErrorOccurred())
            {
                return std::nullopt;
            }
        }
        clang::ASTUnit& activeUnit = macroUnit ? *macroUnit : *ast_;
        auto& context = activeUnit.getASTContext();
        // AB0 S4 (T100): the declarations of the active unit come from an index: the session's own for ast_, a
        //     local one for the macro unit.
        std::optional<CppVagueLinkageIndex> macroUnitIndex;
        const auto activeIndex = [&]() -> CppVagueLinkageIndex&
        {
            if (!macroUnit)
            {
                return vagueLinkageIndexLocked();
            }
            if (!macroUnitIndex)
            {
                macroUnitIndex.emplace();
            }
            macroUnitIndex->refresh(context, 0);
            return *macroUnitIndex;
        };
        std::vector<const clang::FunctionDecl*> selected;
        std::set<std::string> names, symbols;
        for (const auto& request : requests)
        {
            if (request.name.empty() || request.symbol.empty() || !names.insert(request.name).second ||
                !symbols.insert(request.symbol).second)
            {
                return std::nullopt;
            }
            const clang::FunctionDecl* match = nullptr;
            // AB0 S4 (T100): only the top-level declarations named request.name, in order.
            for (const auto* declaration : activeIndex().topLevelNamed(request.name))
            {
                const auto* candidate = llvm::dyn_cast<clang::FunctionDecl>(declaration);
                if (!candidate || candidate->getNameAsString() != request.name ||
                    (candidate->getStorageClass() != clang::SC_Static &&
                     !(candidate->getDefinition() && candidate->getDefinition()->isInlineSpecified())))
                {
                    continue;
                }
                const auto* definition = candidate->getDefinition();
                if (!definition || !definition->hasBody() || (match && match != definition))
                {
                    return std::nullopt;
                }
                match = definition;
            }
            if (!match)
            {
                return std::nullopt;
            }
            selected.push_back(match);
        }
        std::vector<const clang::VarDecl*> selectedGlobals;
        for (const auto& request : globals)
        {
            if (request.name.empty() || request.symbol.empty() || !names.insert(request.name).second ||
                !symbols.insert(request.symbol).second)
            {
                return std::nullopt;
            }
            const clang::VarDecl* match = nullptr;
            // AB0 S4 (T100): as above, for the globals.
            for (const auto* declaration : activeIndex().topLevelNamed(request.name))
            {
                const auto* candidate = llvm::dyn_cast<clang::VarDecl>(declaration);
                if (!candidate || candidate->getNameAsString() != request.name || !candidate->isFileVarDecl() ||
                    candidate->isExternallyVisible())
                {
                    continue;
                }
                const auto* definition = candidate->getDefinition();
                if (!definition)
                {
                    definition = candidate->getActingDefinition();
                }
                if (!definition || (match && match != definition))
                {
                    return std::nullopt;
                }
                match = definition;
            }
            if (!match)
            {
                return std::nullopt;
            }
            selectedGlobals.push_back(match);
        }
        llvm::LLVMContext llvmContext;
        if (!macroUnit)
        {
            clearEarlierErrorsLocked(); // SE1
        }
        auto generator =
            clang::CreateLLVMCodeGen(activeUnit.getDiagnostics(), "nsc.c.inline", activeUnit.getVirtualFileSystemPtr(),
                                     activeUnit.getHeaderSearchOpts(), activeUnit.getPreprocessorOpts(),
                                     activeUnit.getCodeGenOpts(), llvmContext);
        if (!generator)
        {
            return std::nullopt;
        }
        generator->Initialize(context);
        // Register internal definitions so a selected inline body can refer to
        // another static helper or file-scope static without exporting them.
        // AB0 S4 (T100): the top-level declarations of the active unit from its index, in order.
        for (const auto* declaration : activeIndex().topLevelDeclarations())
        {
            if (const auto* function = llvm::dyn_cast<clang::FunctionDecl>(declaration))
            {
                // Item 6.2: a C99 inline definition of the header too. / Tambien una definicion inline C99.
                if ((!function->isExternallyVisible() || function->isInlineSpecified()) &&
                    function->doesThisDeclarationHaveABody() &&
                    !generator->HandleTopLevelDecl(clang::DeclGroupRef(const_cast<clang::FunctionDecl*>(function))))
                {
                    return std::nullopt;
                }
            }
            else if (const auto* variable = llvm::dyn_cast<clang::VarDecl>(declaration))
            {
                if (variable->isFileVarDecl() && !variable->isExternallyVisible() &&
                    !generator->HandleTopLevelDecl(clang::DeclGroupRef(const_cast<clang::VarDecl*>(variable))))
                {
                    return std::nullopt;
                }
                if (variable->isFileVarDecl() && !variable->isExternallyVisible() &&
                    variable->getActingDefinition() == variable)
                {
                    generator->CompleteTentativeDefinition(const_cast<clang::VarDecl*>(variable));
                }
            }
        }
        std::vector<std::string> originalNames;
        for (const auto* function : selected)
        {
            const clang::GlobalDecl declaration(function);
            originalNames.push_back(generator->GetMangledName(declaration).str());
            if (!generator->GetAddrOfGlobal(declaration, false))
            {
                return std::nullopt;
            }
        }
        std::vector<std::string> originalGlobals;
        for (const auto* variable : selectedGlobals)
        {
            const clang::GlobalDecl declaration(variable);
            originalGlobals.push_back(generator->GetMangledName(declaration).str());
            if (!generator->GetAddrOfGlobal(declaration, false))
            {
                return std::nullopt;
            }
        }
        generator->HandleTranslationUnit(context);
        auto module = generator->ReleaseModule();
        if (!module)
        {
            return std::nullopt;
        }
        for (std::size_t i = 0; i < requests.size(); ++i)
        {
            auto* function = module->getFunction(originalNames[i]);
            if (!function || function->isDeclaration() || module->getNamedValue(requests[i].symbol))
            {
                return std::nullopt;
            }
            function->setName(requests[i].symbol);
            function->setLinkage(llvm::GlobalValue::ExternalLinkage);
            // Item 6.2: a C99 inline body comes in a COMDAT named after the original symbol. / Un cuerpo inline C99
            //     viene en un COMDAT con el nombre original.
            function->setComdat(nullptr);
        }
        for (std::size_t i = 0; i < globals.size(); ++i)
        {
            auto* variable = module->getGlobalVariable(originalGlobals[i], true);
            if (!variable || variable->isDeclaration() || module->getNamedValue(globals[i].symbol))
            {
                return std::nullopt;
            }
            variable->setName(globals[i].symbol);
            variable->setLinkage(llvm::GlobalValue::ExternalLinkage);
        }
        if (llvm::verifyModule(*module, &llvm::errs()))
        {
            return std::nullopt;
        }
        std::string ir;
        llvm::raw_string_ostream stream(ir);
        module->print(stream, nullptr);
        return ir;
    }

    std::optional<bool> structurallyEquivalentRecord(const CppInteropSession& other,
                                                     std::string_view name) const override
    {
        // AB0 V1 (B1): the comparison a live session answers. Until now only IndexedCppSession
        //     counted comparisons, so a cold build -- where every session is a live one -- reported
        //     zero of them, and "no comparisons" could not be told apart from "no index to count
        //     them". This counter is the other half.
        basic::PhaseCounters::add("cpp.record-compare.clang-direct");
        const auto* rhs = dynamic_cast<const ClangSession*>(&other);
        if (!rhs || name.empty())
        {
            basic::PhaseCounters::add("cpp.record-compare.clang-direct.unanswerable");
            return std::nullopt;
        }
        if (basic::DiagnosticTrace::enabled(basic::DiagnosticTrace::Channel::Compare))
        {
            basic::DiagnosticTrace::write(basic::DiagnosticTrace::Channel::Compare,
                                          std::string("clang-direct ") + std::string(name) +
                                              (rhs == this ? " same-session" : " cross-session"));
        }
        auto compare = [&]() -> std::optional<bool>
        {
            if (!ast_ || !rhs->ast_ || options_.targetTriple != rhs->options_.targetTriple ||
                (options_.language == rhs->options_.language &&
                 options_.languageStandard != rhs->options_.languageStandard))
            {
                return std::nullopt;
            }
            auto& left = ast_->getASTContext();
            auto& right = rhs->ast_->getASTContext();
            const auto& leftRecords = findComparableRecordsLocked(name);
            const auto& rightRecords = rhs->findComparableRecordsLocked(name);
            if (basic::DiagnosticTrace::enabled(basic::DiagnosticTrace::Channel::Compare))
            {
                basic::DiagnosticTrace::write(basic::DiagnosticTrace::Channel::Compare,
                                              std::string("record candidates ") + std::string(name) + " " +
                                                  std::to_string(leftRecords.size()) + "/" +
                                                  std::to_string(rightRecords.size()));
            }
            if (leftRecords.size() != 1 || rightRecords.size() != 1)
            {
                return std::nullopt;
            }
            const auto& a = left.getASTRecordLayout(leftRecords[0]);
            const auto& b = right.getASTRecordLayout(rightRecords[0]);
            if (left.getCharWidth() != right.getCharWidth() || a.getSize() != b.getSize() ||
                a.getAlignment() != b.getAlignment())
            {
                return false;
            }
            // A C declaration can match a C++ record only when the latter has a C-compatible
            // object layout. Compare offsets as well as size and alignment before checking fields.
            if (options_.language != rhs->options_.language)
            {
                const auto* cppRecord = llvm::dyn_cast<clang::CXXRecordDecl>(
                    leftRecords[0]->getASTContext().getLangOpts().CPlusPlus ? leftRecords[0] : rightRecords[0]);
                if (!cppRecord || !cppRecord->isStandardLayout() || !cppRecord->isTrivial() ||
                    cppRecord->getNumBases() != 0)
                {
                    return false;
                }
                if (a.getFieldCount() != b.getFieldCount())
                {
                    return false;
                }
                for (unsigned i = 0; i < a.getFieldCount(); ++i)
                {
                    if (a.getFieldOffset(i) != b.getFieldOffset(i))
                    {
                        return false;
                    }
                }
            }
            clang::StructuralEquivalenceContext::NonEquivalentDeclSet unequal;
            clang::StructuralEquivalenceContext context(left.getLangOpts(), left, right, unequal,
                                                        clang::StructuralEquivalenceKind::Default, false, false);
            bool equivalent = true;
            if (options_.language != rhs->options_.language)
            {
                // Clang gives C records and C++ records different declaration kinds. Compare
                // their field types rather than asking it to equate those declaration kinds.
                equivalent = leftRecords[0]->isUnion() == rightRecords[0]->isUnion();
                auto l = leftRecords[0]->field_begin();
                auto r = rightRecords[0]->field_begin();
                for (; equivalent && l != leftRecords[0]->field_end(); ++l, ++r)
                {
                    const auto* lf = *l;
                    const auto* rf = *r;
                    equivalent = lf->getName() == rf->getName() && lf->isBitField() == rf->isBitField() &&
                                 lf->isAnonymousStructOrUnion() == rf->isAnonymousStructOrUnion() &&
                                 (!lf->isBitField() || lf->getBitWidthValue() == rf->getBitWidthValue()) &&
                                 context.IsEquivalent(lf->getType(), rf->getType());
                }
            }
            else
            {
                equivalent = context.IsEquivalent(const_cast<clang::RecordDecl*>(leftRecords[0]),
                                                  const_cast<clang::RecordDecl*>(rightRecords[0]));
            }
            if (basic::DiagnosticTrace::enabled(basic::DiagnosticTrace::Channel::Compare))
            {
                basic::DiagnosticTrace::write(basic::DiagnosticTrace::Channel::Compare,
                                              std::string("record result ") + std::string(name) +
                                                  (equivalent ? " equal" : " different"));
            }
            return equivalent;
        };
        if (rhs == this)
        {
            std::lock_guard lock(mutex_);
            return compare();
        }
        std::scoped_lock lock(mutex_, rhs->mutex_);
        return compare();
    }

    std::shared_ptr<const std::vector<CppGlobalDeclaration>> globalsSnapshotShared() const override
    {
        std::lock_guard lock(mutex_);
        if (state_ == CppSessionState::Closed)
        {
            return nullptr;
        }
        if (cache_.globals)
        {
            return cache_.globals;
        }
        if (!ast_)
        {
            return nullptr;
        }
        clang::ASTContext& context = ast_->getASTContext();
        std::unique_ptr<clang::MangleContext> mangler(createSessionMangleContext(context));
        std::vector<CppGlobalDeclaration> result;
        std::set<const clang::VarDecl*> seen;
        collectGlobals(*context.getTranslationUnitDecl(), context, *mangler, seen, result);
        if (context.getLangOpts().CPlusPlus) // NM3: and the macro aliases of namespaces. / Y las macros alias.
        {
            addAlternateGlobalNames(context, result, macroNamespaceAliases(ast_->getPreprocessor(), context));
        }
        const auto& macros = macroConstantsLocked();
        result.insert(result.end(), macros.constants.begin(), macros.constants.end());
        // T19-003: the value of a C macro is imported under its name. / El valor de una macro C se importa con su
        //     nombre.
        for (auto& value : result)
        {
            if (const auto found = macroOfStorage_.find(value.name); found != macroOfStorage_.end())
            {
                value.cMacroStorage = value.name;
                value.name = found->second;
                value.qualifiedName = found->second;
            }
        }
        // EN: T19-041. A macro that is not a constant is a C global of internal linkage with the type the accessor
        //     points to, read-only when the expansion is not an lvalue.
        // ES: T19-041. Una macro no constante es una global C de enlace interno con el tipo al que apunta la
        //     accesora, de solo lectura si la expansion no es un lvalue.
        // X4-04: also inside `extern "C" { }`, where a C++ session declares its accessors. / Tambien dentro de
        //     `extern "C" { }`, donde una sesion C++ declara sus accesoras.
        std::vector<const clang::Decl*> accessorCandidates;
        for (const auto* declaration : context.getTranslationUnitDecl()->decls())
        {
            if (const auto* linkage = llvm::dyn_cast<clang::LinkageSpecDecl>(declaration))
            {
                accessorCandidates.insert(accessorCandidates.end(), linkage->decls_begin(), linkage->decls_end());
            }
            else
            {
                accessorCandidates.push_back(declaration);
            }
        }
        for (const auto* declaration : accessorCandidates)
        {
            const auto* function = llvm::dyn_cast<clang::FunctionDecl>(declaration);
            if (!function || !function->getIdentifier())
            {
                continue;
            }
            const auto found = macroOfAccessor_.find(function->getName().str());
            if (found == macroOfAccessor_.end())
            {
                continue;
            }
            CppGlobalDeclaration value;
            value.name = found->second.first;
            value.qualifiedName = value.name;
            value.type = describeType(function->getReturnType()->getPointeeType(), context);
            if (!found->second.second)
            {
                value.type.isConst = true;
            }
            value.externalSymbol = found->first;
            // T19-041: not `macro`, which marks a constant without storage. / No `macro`, que marca una constante
            //     sin almacenamiento.
            value.cMacroAccessor = found->first;
            value.clangUsr = declarationUsr(function);
            // X4-04: a variable template specialization is reached through its accessor symbol. / Una especializacion
            //     de plantilla de variable se alcanza por el simbolo de su accesora.
            if (value.name.starts_with("__nsc_vt_"))
            {
                value.externalLinkage = true;
            }
            result.push_back(std::move(value));
        }
        // EN: T19-003/C2-08. A macro expansion session reports only the constants of its macros: values with storage
        //     or an accessor already travel as C globals in the producer's catalogue.
        // ES: T19-003/C2-08. Una sesion de expansion de macros informa solo las constantes de sus macros: los valores
        //     con almacenamiento o accesora ya viajan como globales C en el catalogo del productor.
        if (options_.macroExpansionOnly)
        {
            std::erase_if(result,
                          [](const CppGlobalDeclaration& value)
                          {
                              return !value.macro || !value.cMacroStorage.empty() || !value.cMacroAccessor.empty();
                          });
        }
        cache_.globals = std::make_shared<const std::vector<CppGlobalDeclaration>>(std::move(result));
        return cache_.globals;
    }

    std::optional<std::vector<CppGlobalDeclaration>> globalsSnapshot() const override
    {
        const auto shared = globalsSnapshotShared();
        if (!shared)
        {
            return std::nullopt;
        }
        return *shared;
    }

    std::optional<CppGlobalDeclaration> evaluateObjectMacroConstant(std::string_view name) const override
    {
        std::lock_guard lock(mutex_);
        if (!ast_ || name.empty() || name.starts_with("__nsc_") ||
            !(std::isalpha(static_cast<unsigned char>(name.front())) || name.front() == '_') ||
            !std::all_of(name.begin(), name.end(),
                         [](char c)
                         {
                             return std::isalnum(static_cast<unsigned char>(c)) || c == '_';
                         }))
        {
            return std::nullopt;
        }
        auto& preprocessor = ast_->getPreprocessor();
        auto* identifier = preprocessor.getIdentifierInfo(name);
        const auto* info = identifier ? preprocessor.getMacroInfo(identifier) : nullptr;
        if (!info || info->isBuiltinMacro() || info->isFunctionLike() || info->getNumTokens() == 0)
        {
            return std::nullopt;
        }
        const auto& sources = ast_->getSourceManager();
        const auto location = info->getDefinitionLoc();
        if (location.isInvalid() || sources.isWrittenInBuiltinFile(location) ||
            sources.isWrittenInCommandLineFile(location) || sources.isWrittenInScratchSpace(location))
        {
            return std::nullopt;
        }
        const auto sensitivity = macroLocationSensitivity(*info, preprocessor);
        if (sensitivity.site || sensitivity.function)
        {
            return std::nullopt;
        }
        int depth = 0;
        for (const auto& token : info->tokens())
        {
            if (token.isOneOf(clang::tok::l_paren, clang::tok::l_square, clang::tok::l_brace))
            {
                ++depth;
            }
            else if (token.isOneOf(clang::tok::r_paren, clang::tok::r_square, clang::tok::r_brace))
            {
                --depth;
            }
            else if (token.is(clang::tok::comma) && depth == 0)
            {
                return std::nullopt;
            }
            if (const auto* tokenName = token.getIdentifierInfo())
            {
                if (const auto spelled = tokenName->getName();
                    spelled == "__FILE__" || spelled == "__LINE__" || spelled == "__func__" ||
                    spelled == "__FUNCTION__" || spelled == "__builtin_FILE" || spelled == "__builtin_LINE" ||
                    spelled == "__builtin_FUNCTION")
                {
                    return std::nullopt;
                }
            }
        }
        if (depth != 0)
        {
            return std::nullopt;
        }
        const bool cpp = ast_->getASTContext().getLangOpts().CPlusPlus;
        const std::string code =
            source_ +
            (cpp ? "\nconstexpr auto __nsc_macro_single = (" : "\nstatic const __auto_type __nsc_macro_single = (") +
            std::string(name) + ");\n";
        std::vector<CppSessionDiagnostic> diagnostics;
        detail::DiagnosticCollector collector(diagnostics);
        noteSnippetSiteLocked("object-macro-constant"); // AB0 S6 (T109)
        // AB0 V1: over the .pch of the probes when it is ready (runSourceProbeLocked).
        auto unit =
            runSourceProbeLocked(code, detail::buildClangInvocationArguments(options_), &collector, &diagnostics);
        if (!unit || unit->getDiagnostics().hasErrorOccurred())
        {
            return std::nullopt;
        }
        auto& context = unit->getASTContext();
        for (const auto* declaration : context.getTranslationUnitDecl()->decls())
        {
            const auto* variable = llvm::dyn_cast<clang::VarDecl>(declaration);
            if (!variable || !variable->getIdentifier() || variable->getName() != "__nsc_macro_single")
            {
                continue;
            }
            const auto constant = evaluateScalarConstant(*variable, context);
            if (!constant)
            {
                return std::nullopt;
            }
            CppGlobalDeclaration value;
            value.name = std::string(name);
            value.qualifiedName = value.name;
            value.type = describeType(variable->getType(), context);
            value.constantValue = constant;
            value.macro = true;
            return value;
        }
        return std::nullopt;
    }

    std::vector<std::optional<CppGlobalDeclaration>>
    evaluateObjectMacroConstantsBatch(std::span<const std::string> names) const override
    {
        std::lock_guard lock(mutex_);
        std::vector<std::optional<CppGlobalDeclaration>> results(names.size());
        if (!ast_ || names.empty())
        {
            return results;
        }
        auto& preprocessor = ast_->getPreprocessor();
        const auto& sources = ast_->getSourceManager();
        std::vector<std::pair<std::size_t, std::string>> valid;
        valid.reserve(names.size());
        for (std::size_t idx = 0; idx < names.size(); ++idx)
        {
            const std::string_view name = names[idx];
            if (const auto cached = cache_.evaluatedObjectMacroCache.find(name);
                cached != cache_.evaluatedObjectMacroCache.end())
            {
                results[idx] = cached->second;
                continue;
            }
            if (name.empty() || name.starts_with("__nsc_") ||
                !(std::isalpha(static_cast<unsigned char>(name.front())) || name.front() == '_') ||
                !std::all_of(name.begin(), name.end(),
                             [](char c)
                             {
                                 return std::isalnum(static_cast<unsigned char>(c)) || c == '_';
                             }))
            {
                continue;
            }
            auto* identifier = preprocessor.getIdentifierInfo(name);
            const auto* info = identifier ? preprocessor.getMacroInfo(identifier) : nullptr;
            if (!info || info->isBuiltinMacro() || info->isFunctionLike() || info->getNumTokens() == 0)
            {
                continue;
            }
            const auto location = info->getDefinitionLoc();
            if (location.isInvalid() || sources.isWrittenInBuiltinFile(location) ||
                sources.isWrittenInCommandLineFile(location) || sources.isWrittenInScratchSpace(location))
            {
                continue;
            }
            const auto sensitivity = macroLocationSensitivity(*info, preprocessor);
            if (sensitivity.site || sensitivity.function)
            {
                continue;
            }
            int depth = 0;
            bool rejected = false;
            for (const auto& token : info->tokens())
            {
                if (token.isOneOf(clang::tok::l_paren, clang::tok::l_square, clang::tok::l_brace))
                {
                    ++depth;
                }
                else if (token.isOneOf(clang::tok::r_paren, clang::tok::r_square, clang::tok::r_brace))
                {
                    --depth;
                }
                else if (token.is(clang::tok::comma) && depth == 0)
                {
                    rejected = true;
                    break;
                }
                if (const auto* tokenName = token.getIdentifierInfo())
                {
                    if (const auto spelled = tokenName->getName();
                        spelled == "__FILE__" || spelled == "__LINE__" || spelled == "__func__" ||
                        spelled == "__FUNCTION__" || spelled == "__builtin_FILE" || spelled == "__builtin_LINE" ||
                        spelled == "__builtin_FUNCTION")
                    {
                        rejected = true;
                        break;
                    }
                }
            }
            if (rejected || depth != 0)
            {
                continue;
            }
            valid.emplace_back(idx, std::string(name));
        }
        if (valid.empty())
        {
            return results;
        }
        const bool cpp = ast_->getASTContext().getLangOpts().CPlusPlus;
        std::string code = source_ + "\n#line 1 \"__nsc_macro_batch\"\n";
        for (std::size_t slot = 0; slot < valid.size(); ++slot)
        {
            code += (cpp ? "constexpr auto __nsc_macro_b_" : "static const __auto_type __nsc_macro_b_") +
                    std::to_string(slot) + " = (" + valid[slot].second + ");\n";
        }
        std::vector<CppSessionDiagnostic> diagnostics;
        detail::DiagnosticCollector collector(diagnostics);
        auto arguments = detail::buildClangInvocationArguments(options_);
        arguments.push_back("-ferror-limit=0");
        noteSnippetSiteLocked("object-macro-constants-batch"); // AB0 S6 (T109)
        // AB0 V1: over the .pch of the probes when it is ready (runSourceProbeLocked).
        auto unit = runSourceProbeLocked(code, arguments, &collector, &diagnostics);
        if (!unit)
        {
            return results;
        }
        auto& context = unit->getASTContext();
        constexpr std::string_view prefix = "__nsc_macro_b_";
        for (const auto* declaration : context.getTranslationUnitDecl()->decls())
        {
            const auto* variable = llvm::dyn_cast<clang::VarDecl>(declaration);
            if (!variable || !variable->getIdentifier() || variable->isInvalidDecl())
            {
                continue;
            }
            const auto varName = variable->getName();
            if (!varName.starts_with(prefix))
            {
                continue;
            }
            const auto suffix = varName.drop_front(prefix.size());
            if (suffix.empty())
            {
                continue;
            }
            std::size_t slot = 0;
            bool parsedOk = true;
            for (const char ch : suffix)
            {
                if (ch < '0' || ch > '9')
                {
                    parsedOk = false;
                    break;
                }
                slot = slot * 10U + static_cast<std::size_t>(ch - '0');
            }
            if (!parsedOk || slot >= valid.size())
            {
                continue;
            }
            const auto constant = evaluateScalarConstant(*variable, context);
            if (!constant)
            {
                continue;
            }
            CppGlobalDeclaration value;
            value.name = valid[slot].second;
            value.qualifiedName = value.name;
            value.type = describeType(variable->getType(), context);
            value.constantValue = constant;
            value.macro = true;
            results[valid[slot].first] = std::move(value);
        }
        for (const auto& [origIdx, macroName] : valid)
        {
            cache_.evaluatedObjectMacroCache.insert_or_assign(macroName, results[origIdx]);
        }
        return results;
    }

    std::optional<std::pair<std::uint64_t, bool>>
    evaluateIntegerConstantExpression(std::string_view expression) const override
    {
        std::lock_guard lock(mutex_);
        if (!ast_)
        {
            return std::nullopt;
        }
        // C2-04: a static initializer in C must be a constant expression, so Clang rejects anything else. / Un
        //     inicializador static en C debe ser una expresion constante, asi que Clang rechaza lo demas.
        const std::string code =
            source_ + "\nstatic const __auto_type __nsc_integer_constant_probe = (" + std::string(expression) + ");\n";
        std::vector<CppSessionDiagnostic> diagnostics;
        detail::DiagnosticCollector collector(diagnostics);
        auto arguments = detail::buildClangInvocationArguments(options_);
        const bool cpp = ast_->getASTContext().getLangOpts().CPlusPlus;
        std::string adjusted = code;
        if (cpp)
        {
            adjusted = source_ + "\nconstexpr auto __nsc_integer_constant_probe = (" + std::string(expression) + ");\n";
        }
        noteSnippetSiteLocked("integer-constant-probe"); // AB0 S6 (T110)
        // AB0 V1: over the .pch of the probes when it is ready (runSourceProbeLocked).
        auto unit = runSourceProbeLocked(adjusted, arguments, &collector, &diagnostics);
        if (!unit || unit->getDiagnostics().hasErrorOccurred())
        {
            return std::nullopt;
        }
        auto& context = unit->getASTContext();
        for (const auto* declaration : context.getTranslationUnitDecl()->decls())
        {
            const auto* variable = llvm::dyn_cast<clang::VarDecl>(declaration);
            if (!variable || !variable->getIdentifier() || variable->getName() != "__nsc_integer_constant_probe" ||
                !variable->getType()->isIntegerType())
            {
                continue;
            }
            const auto value = evaluateScalarConstant(*variable, context);
            if (!value || value->kind != CppConstantValue::Kind::Integer)
            {
                return std::nullopt;
            }
            return std::make_pair(value->integerBits, variable->getType()->isSignedIntegerType());
        }
        return std::nullopt;
    }

    std::optional<std::string> declareVariableTemplateAccessor(std::string_view spelling) const override
    {
        std::lock_guard lock(mutex_);
        if (!ast_ || !ast_->getASTContext().getLangOpts().CPlusPlus || options_.macroExpansionOnly)
        {
            return std::nullopt;
        }
        std::uint64_t hash = 1469598103934665603ULL;
        for (const unsigned char c : spelling)
        {
            hash ^= c;
            hash *= 1099511628211ULL;
        }
        static constexpr char digits[] = "0123456789abcdef";
        std::string name = "__nsc_vt_";
        for (int shift = 60; shift >= 0; shift -= 4)
        {
            name.push_back(digits[(hash >> shift) & 0xF]);
        }
        const std::string accessor = "__nsc_macro_ref_" + name;
        if (macroOfAccessor_.contains(accessor))
        {
            return name;
        }
        // C linkage keeps the accessor's symbol its name, as for a C macro accessor. / El enlace C conserva el
        //     nombre como simbolo de la accesora.
        const std::string code = source_ + "\nextern \"C\" { inline auto* " + accessor + "() { return &(" +
                                 std::string(spelling) + "); } }\n";
        macroWrapperDiagnostics_.clear();
        noteSnippetSiteLocked("variable-template-accessor"); // AB0 S6 (T110)
        // AB0 V1: not over the .pch of the probes: the unit becomes ast_, and a session AST read from a .pch
        //     publishes other ODR hashes and another order of specializations in its index (see
        //     adoptSyntheticDeclarations).
        llvm::IntrusiveRefCntPtr<llvm::vfs::FileSystem> filesystem(llvm::vfs::createPhysicalFileSystem().release());
        if (filesystem->setCurrentWorkingDirectory(utf8(options_.workingDirectory)))
        {
            return std::nullopt;
        }
        auto unit = detail::runClangSessionAction(code, detail::buildClangInvocationArguments(options_), inputPath_,
                                                  utf8(options_.driverReferencePath), &macroWrapperConsumer_,
                                                  std::move(filesystem), CppCancellationToken{});
        if (!unit || !unit->hasSema() || unit->getDiagnostics().hasErrorOccurred())
        {
            return std::nullopt;
        }
        unit->getDiagnostics().setClient(&consumer_, false);
        ast_ = std::move(unit);
        source_ = code;
        invalidateAstCachesLocked(true);
        synthesizeComplexCarriers(ast_->getASTContext());
        // As after a macro wrapper (T19-003): the new unit instantiates again what Sema did in the old one. / Como
        //     tras un envoltorio de macro: la nueva unidad instancia otra vez lo que Sema hizo en la anterior.
        functionSpecializationNames_.clear();
        nativeStructMirrors_.clear();
        nativeStructMirrorOrder_.clear(); // MM1
        nativeClassMirrors_.clear();      // L-096
        nativeEnumMirrors_.clear();       // L-101
        nativeEnumMirrorOrder_.clear();
        nativeStructLayouts_.clear();
        instantiateNamedSpecializations(ast_->getASTContext(), postParseSema());
        const auto aliasTargets = recordAliasInstantiations_;
        for (const auto& target : aliasTargets)
        {
            instantiateRecordAliasTargetLocked(target);
        }
        const auto uses = templateUses_;
        for (const auto& use : uses)
        {
            instantiateTemplateLocked(use.name, use.function, use.arguments);
        }
        const auto sharedHelpers = makeSharedClassStructures_;
        for (const auto& structure : sharedHelpers)
        {
            instantiateMakeSharedClassLocked(structure);
        }
        const auto deductions = templateDeductions_;
        for (const auto& deduction : deductions)
        {
            deduceFunctionTemplateCallWithExplicitLocked(deduction.name, deduction.arguments,
                                                         deduction.explicitArguments);
        }
        macroOfAccessor_.emplace(accessor, std::make_pair(name, true));
        invalidateAstCachesLocked(false);
        return name;
    }

    std::vector<CppMacroName> macrosSnapshot() const override
    {
        std::lock_guard lock(mutex_);
        if (!ast_)
        {
            return {};
        }
        return macroConstantsLocked().names;
    }

    // NM1: `#define btInverseDynamics btInverseDynamicsBullet3` gives "btInverseDynamicsBullet3".
    std::optional<std::string> identifierMacroExpansion(std::string_view name) const override
    {
        std::lock_guard lock(mutex_);
        if (!ast_ || name.empty())
        {
            return std::nullopt;
        }
        auto& preprocessor = ast_->getPreprocessor();
        auto* identifier = preprocessor.getIdentifierInfo(name);
        const auto* info = identifier ? preprocessor.getMacroInfo(identifier) : nullptr;
        if (!info || info->isBuiltinMacro() || info->isFunctionLike() || info->getNumTokens() != 1)
        {
            return std::nullopt;
        }
        const clang::Token& token = info->getReplacementToken(0);
        if (!token.is(clang::tok::identifier) || !token.getIdentifierInfo())
        {
            return std::nullopt;
        }
        return token.getIdentifierInfo()->getName().str();
    }

    std::optional<std::vector<CppNamespaceDeclaration>> namespacesSnapshot() const override
    {
        std::lock_guard lock(mutex_);
        if (state_ == CppSessionState::Closed)
        {
            return std::nullopt;
        }
        if (cache_.namespaces)
        {
            return *cache_.namespaces;
        }
        if (!ast_)
        {
            return std::nullopt;
        }
        // T19-003: a macro expansion session reports only its macros. / Solo sus macros.
        if (options_.macroExpansionOnly)
        {
            cache_.namespaces.emplace();
            return *cache_.namespaces;
        }
        clang::ASTContext& context = ast_->getASTContext();
        std::vector<CppNamespaceDeclaration> result;
        std::set<const clang::NamespaceDecl*> seen;
        collectNamespaces(*context.getTranslationUnitDecl(), context, false, seen, result);
        cache_.namespaces = result;
        return result;
    }

    std::optional<std::vector<std::filesystem::path>> sourceFilesSnapshot() const override
    {
        std::lock_guard lock(mutex_);
        if (!ast_)
        {
            return std::nullopt;
        }
        const auto& sources = ast_->getSourceManager();
        std::vector<std::filesystem::path> result;
        for (auto it = sources.fileinfo_begin(); it != sources.fileinfo_end(); ++it)
        {
            auto path = pathFromUtf8(it->first.getName().str().c_str());
            if (path.is_relative())
            {
                path = options_.workingDirectory / path;
            }
            result.push_back(path.lexically_normal());
        }
        std::sort(result.begin(), result.end());
        result.erase(std::unique(result.begin(), result.end()), result.end());
        return result;
    }

    std::optional<std::vector<CppSourceFileContent>> sourceFileContentsSnapshot() const override
    {
        std::lock_guard lock(mutex_);
        if (state_ == CppSessionState::Closed)
        {
            return std::nullopt;
        }
        if (cache_.sourceFileContents)
        {
            return *cache_.sourceFileContents;
        }
        if (!ast_)
        {
            return std::nullopt;
        }
        const auto& sources = ast_->getSourceManager();
        std::vector<CppSourceFileContent> result;
        for (auto it = sources.fileinfo_begin(); it != sources.fileinfo_end(); ++it)
        {
            if (!it->second)
            {
                return std::nullopt;
            }
            auto contents = it->second->getBufferDataIfLoaded();
            if (!contents)
            {
                return std::nullopt;
            }
            auto path = pathFromUtf8(it->first.getName().str().c_str());
            if (path.is_relative())
            {
                path = options_.workingDirectory / path;
            }
            const void* cacheKey = static_cast<const void*>(it->second);
            auto [digestIt, inserted] = cache_.fileBufferDigests.try_emplace(cacheKey);
            if (inserted)
            {
                const auto* bytes = reinterpret_cast<const std::uint8_t*>(contents->data());
                digestIt->second = basic::sha256(std::span<const std::uint8_t>(bytes, contents->size()));
            }
            result.push_back({path.lexically_normal(), contents->size(), digestIt->second});
        }
        std::sort(result.begin(), result.end(),
                  [](const auto& a, const auto& b)
                  {
                      return a.path < b.path;
                  });
        for (std::size_t i = 1; i < result.size(); ++i)
        {
            if (result[i - 1].path == result[i].path)
            {
                return std::nullopt;
            }
        }
        cache_.sourceFileContents = result;
        return result;
    }

    std::optional<basic::Sha256Digest> preprocessingFingerprint() const override
    {
        std::lock_guard lock(mutex_);
        return state_ != CppSessionState::Closed ? preprocessingFingerprint_ : std::nullopt;
    }

    // T19-003: `-E -dD` of the analyzed source. / `-E -dD` de la fuente analizada.
    std::optional<std::string> preprocessedSourceWithMacros() const override
    {
        std::lock_guard lock(mutex_);
        if (state_ == CppSessionState::Closed)
        {
            return std::nullopt;
        }
        llvm::IntrusiveRefCntPtr<llvm::vfs::FileSystem> filesystem(llvm::vfs::createPhysicalFileSystem().release());
        if (filesystem->setCurrentWorkingDirectory(utf8(options_.workingDirectory)))
        {
            return std::nullopt;
        }
        return detail::preprocessClangSessionSource(originalSource_, detail::buildClangInvocationArguments(options_),
                                                    inputPath_, utf8(options_.driverReferencePath),
                                                    std::move(filesystem));
    }

    void releaseAst() override
    {
        std::lock_guard lock(mutex_);
        ast_.reset();
        translationUnitScope_.reset();
        translationUnitScopeOwner_ = nullptr;
        nativeStructMirrors_.clear();
        nativeStructMirrorOrder_.clear();
        nativeClassMirrors_.clear(); // L-096
        nativeEnumMirrors_.clear();  // L-101
        nativeEnumMirrorOrder_.clear();
        templateAlternates_.reset();
        cache_.indexesBuilt = false;
        cache_.recordsByQualifiedName.clear();
        cache_.tagsByUsr.clear();
        cache_.namespaceTemplates.clear();
        cache_.templatesByNameBuilt = false;
        cache_.templatesByQualifiedName.clear();
    }

    CppSessionCloseResult close() override
    {
        std::lock_guard lock(mutex_);
        if (state_ == CppSessionState::Closed)
        {
            return {};
        }
        state_ = CppSessionState::Closing;
        ast_.reset();
        acceptedMacroWrappers_.clear();
        acceptedMacroWrapperNames_.clear();
        acceptedMacroWrapperByExternalSymbol_.clear();
        invalidateAstCachesLocked(true);
        state_ = CppSessionState::Closed;
        return {};
    }

    struct PendingMacroDeclarations
    {
        std::string code;
        std::vector<std::string> values;
        std::vector<std::string> types;
        std::vector<std::pair<std::string, bool>> accessors;

        bool contains(std::string_view name) const
        {
            for (const auto& v : values)
            {
                if (v == name)
                {
                    return true;
                }
            }
            for (const auto& t : types)
            {
                if (t == name)
                {
                    return true;
                }
            }
            for (const auto& [a, lvalue] : accessors)
            {
                if (a == name)
                {
                    return true;
                }
            }
            return false;
        }
    };

    CppSessionOpenFailure initialize(const CppCancellationToken& cancellation)
    {
        auto failure = [this](std::string phase, std::string message)
        {
            return CppSessionOpenFailure{std::move(phase), std::move(message), diagnostics_};
        };
        if (cancellation.cancelled())
        {
            return failure("cancel", "C/C++ session opening was cancelled");
        }
        std::error_code ec;
        // AB0 I3 (T141): the driver reference is no longer required: the in-process driver runs under a fixed name
        //     (kInProcessClangDriverName, T142), and the only thing a Clang root must provide is the resource
        //     include directory checked below. No bin\clang.exe is required (none was opened before either).
        if (options_.languageStandard.empty() || options_.targetTriple.empty() ||
            !options_.workingDirectory.is_absolute() || !options_.resourceDirectory.is_absolute())
        {
            return failure("options", "language standard, target and absolute directories are required");
        }
        if (options_.volatileMode != CppVolatileMode::Default && options_.volatileMode != CppVolatileMode::Microsoft &&
            options_.volatileMode != CppVolatileMode::Iso)
        {
            return failure("options", "invalid C/C++ volatile mode");
        }
        if (!std::filesystem::is_directory(options_.workingDirectory, ec) || ec)
        {
            return failure("options", "working directory is not accessible");
        }
        ec.clear();
        if (!std::filesystem::is_directory(options_.resourceDirectory / "include", ec) || ec)
        {
            return failure("options", "Clang resource include directory is not accessible");
        }

        llvm::IntrusiveRefCntPtr<llvm::vfs::FileSystem> filesystem(llvm::vfs::createPhysicalFileSystem().release());
        if (const auto error = filesystem->setCurrentWorkingDirectory(utf8(options_.workingDirectory)))
        {
            return failure("options", "cannot set session working directory: " + error.message());
        }
        filesystem = detail::makeCancellationFileSystem(std::move(filesystem), cancellation);

        std::filesystem::path inputPath;
        std::string source;
        if (const auto* file = std::get_if<CppFileInput>(&options_.input))
        {
            inputPath = file->path;
            if (inputPath.empty())
            {
                return failure("input", "input file path is empty");
            }
            if (inputPath.is_relative())
            {
                inputPath = options_.workingDirectory / inputPath;
            }
            auto contents = filesystem->getBufferForFile(utf8(inputPath));
            if (cancellation.cancelled())
            {
                return failure("cancel", "C/C++ session opening was cancelled");
            }
            if (!contents)
            {
                return failure("input", "cannot read input file: " + contents.getError().message());
            }
            source = (*contents)->getBuffer().str();
        }
        else
        {
            const auto& buffer = std::get<CppBufferInput>(options_.input);
            inputPath = buffer.virtualPath;
            if (inputPath.empty())
            {
                return failure("input", "virtual input file path is empty");
            }
            if (inputPath.is_relative())
            {
                inputPath = options_.workingDirectory / inputPath;
            }
            source = buffer.contents;
        }
        const auto args = detail::buildClangInvocationArguments(options_);
        source_ = source;
        originalSource_ = source;
        inputPath_ = utf8(inputPath);
        startProbePchLocked(); // AB0 V1: built while the parse below runs.

        noteSnippetSiteLocked("initialize"); // AB0 S6 (T111)
        ast_ = detail::runClangSessionAction(
            source, args, utf8(inputPath), utf8(options_.driverReferencePath), &consumer_, std::move(filesystem),
            cancellation, nullptr, options_.capturePreprocessingFingerprint ? &preprocessingFingerprint_ : nullptr);
        if (cancellation.cancelled())
        {
            ast_.reset();
            return failure("cancel", "C/C++ session opening was cancelled");
        }
        const bool capturedError = std::any_of(diagnostics_.begin(), diagnostics_.end(),
                                               [](const auto& diagnostic)
                                               {
                                                   return diagnostic.severity == CppSessionDiagnosticSeverity::Error ||
                                                          diagnostic.severity == CppSessionDiagnosticSeverity::Fatal;
                                               });
        if (!ast_ || capturedError || ast_->getDiagnostics().hasErrorOccurred())
        {
            ast_.reset();
            return failure("parse", "Clang could not analyze the translation unit");
        }
        if (!ast_->hasSema())
        {
            ast_.reset();
            return failure("parse", "Clang did not retain the semantic context");
        }
        // T19-001: the carriers of the `_Complex` types of the unit. / Los portadores de los `_Complex` de la unidad.
        synthesizeComplexCarriers(ast_->getASTContext());
        // EN: T09-03. Collect all synthetic initialize() declarations (macros, C _Complex operators, C++ vector
        //     operators, C builtin wrappers) and adopt them in one single Clang reparse, running
        //     instantiateNamedSpecializations only once at the end.
        PendingMacroDeclarations pendingMacros;
        macroConstantsLocked(&pendingMacros);
        const std::string complexCode = collectCComplexOperatorCode();
        const std::string vectorCode = collectCppVectorOperatorCode();
        auto builtinCandidates = collectCBuiltinWrapperCandidates();

        const auto commitPendingMacros = [&]()
        {
            for (const auto& name : pendingMacros.values)
            {
                macroOfStorage_.emplace("__nsc_macro_value_" + name, name);
            }
            for (const auto& name : pendingMacros.types)
            {
                macroOfType_.emplace("__nsc_macro_type_" + name, name);
            }
            for (const auto& [name, lvalue] : pendingMacros.accessors)
            {
                macroOfAccessor_.emplace((lvalue ? "__nsc_macro_ref_" : "__nsc_macro_get_") + name,
                                         std::make_pair(name, lvalue));
            }
        };
        const auto rollbackPendingMacroNames = [&]()
        {
            if (!macroConstants_)
            {
                return;
            }
            std::unordered_set<std::string_view> dropped;
            for (const auto& name : pendingMacros.values)
            {
                dropped.insert(name);
            }
            for (const auto& name : pendingMacros.types)
            {
                dropped.insert(name);
            }
            for (const auto& [name, lvalue] : pendingMacros.accessors)
            {
                dropped.insert(name);
            }
            for (auto& macro : macroConstants_->names)
            {
                if (!macro.functionLike && dropped.contains(macro.name))
                {
                    macro.constant = false;
                }
            }
        };

        std::string allBuiltinCode;
        std::set<std::string> allBuiltinNames;
        for (const auto& [name, line] : builtinCandidates)
        {
            allBuiltinCode += line;
            allBuiltinNames.insert(name);
        }
        const std::string combinedCode = pendingMacros.code + complexCode + vectorCode + allBuiltinCode;
        if (!combinedCode.empty())
        {
            if (adoptSyntheticDeclarations(combinedCode, !allBuiltinCode.empty()))
            {
                commitPendingMacros();
                if (!allBuiltinNames.empty())
                {
                    builtinWrapped_ = std::move(allBuiltinNames);
                }
            }
            else
            {
                // Fault-isolated fallback: adopt non-builtin synthetics first, then filter builtin wrappers.
                const std::string nonBuiltinCode = pendingMacros.code + complexCode + vectorCode;
                if (!nonBuiltinCode.empty())
                {
                    if (adoptSyntheticDeclarations(nonBuiltinCode, false))
                    {
                        commitPendingMacros();
                    }
                    else
                    {
                        if (!pendingMacros.code.empty())
                        {
                            if (adoptSyntheticDeclarations(pendingMacros.code, false))
                            {
                                commitPendingMacros();
                            }
                            else
                            {
                                rollbackPendingMacroNames();
                            }
                        }
                        if (!complexCode.empty())
                        {
                            adoptSyntheticDeclarations(complexCode, false);
                        }
                        if (!vectorCode.empty())
                        {
                            adoptSyntheticDeclarations(vectorCode, false);
                        }
                    }
                }
                if (!builtinCandidates.empty())
                {
                    adoptCBuiltinWrappersWithRejection(std::move(builtinCandidates));
                }
            }
        }
        if (ast_->getASTContext().getLangOpts().CPlusPlus)
        {
            instantiateNamedSpecializations(ast_->getASTContext(), postParseSema());
        }
        synthesizeComplexCarriers(ast_->getASTContext());
        invalidateAstCachesLocked(true);
        state_ = CppSessionState::Ready;
        return {};
    }

private:
    // EN: T19-005. The type an alias template specialization names, as NativeSharp writes it. A record is completed
    //     as its first use in C++ would; a class template specialization among them is imported like one that
    //     NativeSharp names directly. A type with no NativeSharp spelling is rejected with the reason.
    // ES: T19-005. El tipo que nombra una especializacion de plantilla alias, como lo escribe NativeSharp. Un record se
    //     completa como lo haria su primer uso en C++; una especializacion de plantilla de clase entre ellos se importa
    //     como una que NativeSharp nombra directamente. Un tipo sin ortografia NativeSharp se rechaza con el motivo.
    CppTemplateInstantiation& describeAliasTarget(clang::ASTContext& context, clang::Sema& sema, clang::QualType type,
                                                  clang::SourceLocation location,
                                                  CppTemplateInstantiation& result) const
    {
        CppTemplateAliasTarget target;
        clang::QualType current = type.getCanonicalType();
        while (current->isPointerType() && target.pointerDepth < 16)
        {
            ++target.pointerDepth;
            current = current->getPointeeType().getCanonicalType();
        }
        const auto reject = [&](std::string why) -> CppTemplateInstantiation&
        {
            result.diagnostics.push_back("the alias template names '" +
                                         type.getCanonicalType().getAsString(context.getPrintingPolicy()) + "', " +
                                         std::move(why));
            return result;
        };
        if (current.hasQualifiers())
        {
            return reject("a qualified type that NativeSharp cannot name");
        }
        if (const auto* builtin = current->getAs<clang::BuiltinType>())
        {
            switch (builtin->getKind())
            {
            case clang::BuiltinType::Bool:
                target.builtin = "bool";
                break;
            case clang::BuiltinType::SChar:
                target.builtin = "signed char";
                break;
            case clang::BuiltinType::UChar:
                target.builtin = "unsigned char";
                break;
            case clang::BuiltinType::Short:
                target.builtin = "short";
                break;
            case clang::BuiltinType::UShort:
                target.builtin = "unsigned short";
                break;
            case clang::BuiltinType::WChar_U:
            case clang::BuiltinType::WChar_S:
                target.builtin = "wchar_t";
                break;
            case clang::BuiltinType::Int:
                target.builtin = "int";
                break;
            case clang::BuiltinType::UInt:
                target.builtin = "unsigned int";
                break;
            case clang::BuiltinType::LongLong:
                target.builtin = "long long";
                break;
            case clang::BuiltinType::ULongLong:
                target.builtin = "unsigned long long";
                break;
            case clang::BuiltinType::Float:
                target.builtin = "float";
                break;
            case clang::BuiltinType::Double:
                target.builtin = "double";
                break;
            case clang::BuiltinType::Void:
                if (target.pointerDepth)
                {
                    target.builtin = "void";
                    break;
                }
                [[fallthrough]];
            default:
                return reject("a builtin type that has no NativeSharp keyword");
            }
        }
        else if (const auto* tag = current->getAsTagDecl())
        {
            if (const auto* record = llvm::dyn_cast<clang::CXXRecordDecl>(tag);
                record && !target.pointerDepth &&
                sema.RequireCompleteType(location, current, clang::diag::err_incomplete_type))
            {
                return reject("an incomplete record");
            }
            std::vector<std::string> path;
            if (const auto* specialization = llvm::dyn_cast<clang::ClassTemplateSpecializationDecl>(tag))
            {
                const auto name = cppSpecializationName(*specialization);
                if (!name)
                {
                    return reject("a specialization that cannot be imported as a NativeSharp type");
                }
                path.push_back(*name);
                result.clangUsr = declarationUsr(specialization);
                std::vector<const clang::CXXRecordDecl*> touched;
                instantiateNamedSpecializations(context, sema, current, location, &touched);
                recordTouchedRecordLocked(specialization);
                for (const auto* rec : touched)
                {
                    recordTouchedRecordLocked(rec);
                }
            }
            else
            {
                if (tag->getName().empty())
                {
                    return reject("an unnamed type");
                }
                path.push_back(tag->getNameAsString());
                result.clangUsr = declarationUsr(tag);
            }
            for (const clang::DeclContext* parent = tag->getDeclContext(); parent && !parent->isTranslationUnit();
                 parent = parent->getParent())
            {
                if (const auto* ns = llvm::dyn_cast<clang::NamespaceDecl>(parent))
                {
                    if (ns->isAnonymousNamespace())
                    {
                        return reject("a type of an anonymous namespace");
                    }
                    path.push_back(ns->getNameAsString());
                }
                else if (const auto* enclosing = llvm::dyn_cast<clang::RecordDecl>(parent))
                {
                    const auto name = cppEnclosingRecordName(*enclosing).value_or(enclosing->getNameAsString());
                    if (name.empty())
                    {
                        return reject("a type of an unnamed record");
                    }
                    path.push_back(name);
                }
                else if (!llvm::isa<clang::LinkageSpecDecl>(parent) && !llvm::isa<clang::ExportDecl>(parent))
                {
                    return reject("a local type");
                }
            }
            std::reverse(path.begin(), path.end());
            target.path = std::move(path);
        }
        else
        {
            return reject("a type that NativeSharp cannot name through a C++ alias");
        }
        result.instantiated = true;
        result.name = target.builtin.empty() ? target.path.back() : target.builtin;
        result.aliasTarget = std::move(target);
        result.nativeLayouts = nativeStructLayouts_;
        invalidateAstCachesLocked(false);
        return result;
    }

    // EN: T19-005. Every name of a namespace-scope template: its own (templateNames) and those that a
    //     using-declaration (`using T::Box;`), a using-directive (`using namespace T;`) or a namespace alias
    //     (`namespace A = T;`) gives it, as C++ name lookup finds it through them.
    // ES: T19-005. Todos los nombres de una plantilla de un namespace: los suyos (templateNames) y los que le dan una
    //     declaracion using, una directiva using o un alias de namespace, como la encuentra la busqueda de C++.
    std::vector<std::string> allTemplateNames(const clang::TemplateDecl& declaration) const
    {
        auto names = templateNames(declaration);
        if (!templateAlternates_)
        {
            templateAlternates_.emplace();
            std::vector<std::pair<std::string, std::string>> prefixes; // here prefix, nominated prefix
            std::vector<std::pair<const clang::Decl*, std::string>> shadows;
            std::function<void(const clang::DeclContext&)> visit = [&](const clang::DeclContext& scope)
            {
                for (const auto* item : scope.decls())
                {
                    if (const auto* nested = llvm::dyn_cast<clang::NamespaceDecl>(item))
                    {
                        if (!nested->isAnonymousNamespace())
                        {
                            visit(*nested);
                        }
                        continue;
                    }
                    if (llvm::isa<clang::LinkageSpecDecl>(item) || llvm::isa<clang::ExportDecl>(item))
                    {
                        visit(*llvm::cast<clang::DeclContext>(item));
                        continue;
                    }
                    const auto here = fullNamespacePath(item->getDeclContext());
                    if (!here)
                    {
                        continue;
                    }
                    const auto join = [&](const std::string& name)
                    {
                        return here->empty() ? name : *here + "::" + name;
                    };
                    if (const auto* shadow = llvm::dyn_cast<clang::UsingShadowDecl>(item))
                    {
                        if (const auto* target = llvm::dyn_cast<clang::TemplateDecl>(shadow->getTargetDecl()))
                        {
                            shadows.emplace_back(target->getCanonicalDecl(), join(target->getNameAsString()));
                        }
                    }
                    else if (const auto* directive = llvm::dyn_cast<clang::UsingDirectiveDecl>(item))
                    {
                        const auto there = directive->getNominatedNamespace()
                                               ? fullNamespacePath(directive->getNominatedNamespace())
                                               : std::nullopt;
                        if (there && !there->empty() && *there != *here)
                        {
                            prefixes.emplace_back(here->empty() ? "" : *here + "::", *there + "::");
                        }
                    }
                    else if (const auto* alias = llvm::dyn_cast<clang::NamespaceAliasDecl>(item))
                    {
                        const auto there =
                            alias->getNamespace() ? fullNamespacePath(alias->getNamespace()) : std::nullopt;
                        if (there && !there->empty())
                        {
                            prefixes.emplace_back(join(alias->getNameAsString()) + "::", *there + "::");
                        }
                    }
                }
            };
            visit(*ast_->getASTContext().getTranslationUnitDecl());
            for (const auto& [target, name] : shadows)
            {
                templateAlternates_->emplace(target, name);
            }
            if (!prefixes.empty())
            {
                visitNamespaceTemplates(
                    [&](const clang::TemplateDecl& candidate, bool)
                    {
                        for (const auto& own : templateNames(candidate))
                        {
                            for (const auto& [here, there] : prefixes)
                            {
                                if (own.starts_with(there))
                                {
                                    templateAlternates_->emplace(candidate.getCanonicalDecl(),
                                                                 here + own.substr(there.size()));
                                }
                            }
                        }
                    });
            }
            // EN: STK position2d. An object-like macro whose expansion is one identifier that names a template
            //     (Irrlicht `#define position2d vector2d`) is replaced wherever it is written, so `N::position2d<T>`
            //     names `N::vector2d<T>` in every scope that declares the template, as L-085 does for top-level
            //     types. A name some template already has keeps its meaning.
            // ES: Una macro de objeto cuya expansion es un identificador que nombra una plantilla se reemplaza donde
            //     se escriba, asi que `N::position2d<T>` nombra `N::vector2d<T>` en todo ambito que declare la
            //     plantilla, como hace L-085 para los tipos de nivel superior.
            std::map<std::string, std::vector<std::string>> macroTargets; // expansion -> macro names
            auto& preprocessor = ast_->getPreprocessor();
            for (const auto& [identifier, state] : preprocessor.macros())
            {
                const auto* info = identifier ? preprocessor.getMacroInfo(identifier) : nullptr;
                if (!info || info->isBuiltinMacro() || info->isFunctionLike() || info->getNumTokens() != 1)
                {
                    continue;
                }
                const clang::Token& token = info->getReplacementToken(0);
                if (token.is(clang::tok::identifier) && token.getIdentifierInfo() &&
                    token.getIdentifierInfo() != identifier)
                {
                    macroTargets[token.getIdentifierInfo()->getName().str()].push_back(identifier->getName().str());
                }
            }
            if (!macroTargets.empty())
            {
                std::set<std::string> owned;
                visitNamespaceTemplates(
                    [&](const clang::TemplateDecl& candidate, bool)
                    {
                        for (auto& own : templateNames(candidate))
                        {
                            owned.insert(std::move(own));
                        }
                    });
                visitNamespaceTemplates(
                    [&](const clang::TemplateDecl& candidate, bool)
                    {
                        const auto targets = macroTargets.find(candidate.getNameAsString());
                        if (targets == macroTargets.end())
                        {
                            return;
                        }
                        for (const auto& own : templateNames(candidate))
                        {
                            if (!own.ends_with(targets->first))
                            {
                                continue;
                            }
                            const std::string prefix = own.substr(0, own.size() - targets->first.size());
                            for (const auto& macro : targets->second)
                            {
                                if (!owned.contains(prefix + macro))
                                {
                                    templateAlternates_->emplace(candidate.getCanonicalDecl(), prefix + macro);
                                }
                            }
                        }
                    });
            }
        }
        const auto [first, last] = templateAlternates_->equal_range(declaration.getCanonicalDecl());
        for (auto alternate = first; alternate != last; ++alternate)
        {
            if (std::find(names.begin(), names.end(), alternate->second) == names.end())
            {
                names.push_back(alternate->second);
            }
        }
        return names;
    }

    // T13-006: the names of a namespace-scope template. / Los nombres de una plantilla de un namespace.
    static std::vector<std::string> templateNames(const clang::TemplateDecl& declaration)
    {
        std::vector<std::string> names{declaration.getQualifiedNameAsString()};
        if (const auto path = fullNamespacePath(declaration.getDeclContext()))
        {
            auto spelled = path->empty() ? declaration.getNameAsString() : *path + "::" + declaration.getNameAsString();
            if (spelled != names.front())
            {
                names.push_back(std::move(spelled));
            }
        }
        return names;
    }

    // EN: T14-001, T14-002. The object-like macros that the header and the headers it includes define (including
    //     system headers, but not compiler builtins or the command line) are evaluated by Clang: the source is analyzed
    //     again with one constant per macro initialized with its expansion, and a macro whose expansion is a scalar
    //     constant (integer, enum, bool, floating) becomes a constant with the type Clang deduces. Function-like
    //     macros and other expansions are named so NativeSharp can say why they are not imported.
    // ES: T14-001, T14-002. Las macros de objeto que definen el encabezado y los que incluye (tambien los del sistema,
    //     pero no las predefinidas ni las de linea de ordenes) las evalua Clang: la fuente se analiza otra vez con una
    //     constante por macro inicializada con su expansion, y una macro cuya expansion es una constante escalar
    //     (entera, enum, bool, flotante) pasa a ser una constante con el tipo que deduce Clang. Las macros de funcion y
    //     las demas expansiones se nombran para que NativeSharp diga por que no se importan.
    struct MacroConstants
    {
        std::vector<CppGlobalDeclaration> constants;
        std::vector<CppMacroName> names;
    };

    struct MacroLocationSensitivity
    {
        bool site = false;
        bool function = false;
        bool volatileBuiltin = false;
    };

    static MacroLocationSensitivity macroLocationSensitivity(const clang::MacroInfo& root,
                                                             clang::Preprocessor& preprocessor)
    {
        MacroLocationSensitivity result;
        std::set<const clang::MacroInfo*> visited;
        const auto visit = [&](const auto& self, const clang::MacroInfo& info) -> void
        {
            if (!visited.insert(&info).second)
            {
                return;
            }
            for (const auto& token : info.tokens())
            {
                const auto* identifier = token.getIdentifierInfo();
                if (!identifier || (info.isFunctionLike() && info.getParameterNum(identifier) >= 0))
                {
                    continue;
                }
                const auto name = identifier->getName();
                // AB0 S3 (T058): __COUNTER__, __DATE__, __TIME__ and __TIMESTAMP__ take their value from where and
                // when the synthetic unit expands them, like __FILE__ and __LINE__, so they get the same exclusion.
                if (name == "__FILE__" || name == "__LINE__" || name == "__builtin_FILE" || name == "__builtin_LINE")
                {
                    result.site = true;
                }
                else if (name == "__COUNTER__" || name == "__DATE__" || name == "__TIME__" || name == "__TIMESTAMP__")
                {
                    result.site = true;
                    result.volatileBuiltin = true;
                }
                else if (name == "__func__" || name == "__FUNCTION__" || name == "__builtin_FUNCTION")
                {
                    result.function = true;
                }
                else if (const auto* nested = preprocessor.getMacroInfo(identifier);
                         nested && !nested->isBuiltinMacro())
                {
                    self(self, *nested);
                }
            }
        };
        visit(visit, root);
        return result;
    }

    // EN: MC5. Whether the expansion of `info` reaches `_Pragma` or `__pragma`, directly or through the macros it
    //     names. The parameters of a function-like macro are not followed.
    static bool macroExpandsToPragma(const clang::MacroInfo& info, clang::Preprocessor& preprocessor,
                                     std::set<const clang::MacroInfo*>& visited)
    {
        if (!visited.insert(&info).second)
        {
            return false;
        }
        for (const auto& token : info.tokens())
        {
            const auto* identifier = token.getIdentifierInfo();
            if (!identifier || (info.isFunctionLike() && info.getParameterNum(identifier) >= 0))
            {
                continue;
            }
            const auto name = identifier->getName();
            if (name == "_Pragma" || name == "__pragma")
            {
                return true;
            }
            const clang::MacroInfo* nested = preprocessor.getMacroInfo(identifier);
            if (nested && !nested->isBuiltinMacro() && macroExpandsToPragma(*nested, preprocessor, visited))
            {
                return true;
            }
        }
        return false;
    }

    static bool macroExpandsToPragma(const clang::MacroInfo& info, clang::Preprocessor& preprocessor)
    {
        std::set<const clang::MacroInfo*> visited;
        return macroExpandsToPragma(info, preprocessor, visited);
    }

    struct DirectMacroEvaluation
    {
        clang::QualType type;
        CppConstantValue constant;
    };

    static std::pair<std::size_t, std::size_t> stripOuterMacroParens(llvm::ArrayRef<clang::Token> tokens)
    {
        std::size_t begin = 0;
        std::size_t end = tokens.size();
        while (end - begin >= 2 && tokens[begin].is(clang::tok::l_paren) && tokens[end - 1].is(clang::tok::r_paren))
        {
            int depth = 0;
            bool wrapped = true;
            for (std::size_t i = begin; i < end; ++i)
            {
                if (tokens[i].is(clang::tok::l_paren))
                {
                    ++depth;
                }
                else if (tokens[i].is(clang::tok::r_paren))
                {
                    --depth;
                    if (depth == 0 && i + 1 < end)
                    {
                        wrapped = false;
                        break;
                    }
                }
            }
            if (!wrapped || depth != 0)
            {
                break;
            }
            ++begin;
            --end;
        }
        return {begin, end};
    }

    static bool isTrivialNarrowStringMacro(const clang::MacroInfo& info, clang::Preprocessor& preprocessor)
    {
        const auto tokens = info.tokens();
        const auto [begin, end] = stripOuterMacroParens(tokens);
        if (end - begin != 1 || !tokens[begin].is(clang::tok::string_literal))
        {
            return false;
        }
        const std::string spelling = preprocessor.getSpelling(tokens[begin]);
        return spelling.size() >= 2 && spelling.front() == '"' && spelling.back() == '"';
    }

    static std::optional<DirectMacroEvaluation>
    tryEvaluateTrivialMacroTokens(const clang::MacroInfo& info, clang::Preprocessor& preprocessor,
                                  clang::ASTContext& context,
                                  const std::unordered_map<std::string_view, DirectMacroEvaluation>& resolved)
    {
        const auto tokens = info.tokens();
        auto [begin, end] = stripOuterMacroParens(tokens);
        if (begin >= end)
        {
            return std::nullopt;
        }
        clang::tok::TokenKind unary = clang::tok::unknown;
        if (end - begin == 2 && tokens[begin].isOneOf(clang::tok::plus, clang::tok::minus, clang::tok::tilde))
        {
            unary = tokens[begin].getKind();
            ++begin;
        }
        if (end - begin != 1)
        {
            return std::nullopt;
        }
        const clang::Token& tok = tokens[begin];
        if (tok.is(clang::tok::numeric_constant))
        {
            const std::string spelling = preprocessor.getSpelling(tok);
            if (spelling.empty() || spelling.find('\'') != std::string::npos)
            {
                return std::nullopt;
            }
            const bool isHex = spelling.size() > 2 && spelling[0] == '0' && (spelling[1] == 'x' || spelling[1] == 'X');
            const bool isBin = spelling.size() > 2 && spelling[0] == '0' && (spelling[1] == 'b' || spelling[1] == 'B');
            const bool hasDot = spelling.find('.') != std::string::npos;
            const bool hasDecExp = !isHex && !isBin &&
                                   (spelling.find('e') != std::string::npos || spelling.find('E') != std::string::npos);
            const bool hasHexExp =
                isHex && (spelling.find('p') != std::string::npos || spelling.find('P') != std::string::npos);
            if (hasDot || hasDecExp || hasHexExp)
            {
                if (hasHexExp || isBin || unary == clang::tok::tilde)
                {
                    return std::nullopt;
                }
                std::size_t suffixStart = spelling.size();
                clang::QualType floatType = context.DoubleTy;
                const char last = spelling.back();
                if (last == 'f' || last == 'F')
                {
                    floatType = context.FloatTy;
                    --suffixStart;
                }
                else if (last == 'l' || last == 'L')
                {
                    if (context.getTypeSize(context.LongDoubleTy) > 64)
                    {
                        return std::nullopt;
                    }
                    floatType = context.LongDoubleTy;
                    --suffixStart;
                }
                if (suffixStart == 0)
                {
                    return std::nullopt;
                }
                const std::string numStr = spelling.substr(0, suffixStart);
                errno = 0;
                char* endPtr = nullptr;
                double value = std::strtod(numStr.c_str(), &endPtr);
                if (errno != 0 || endPtr != numStr.c_str() + numStr.size() || !std::isfinite(value))
                {
                    return std::nullopt;
                }
                if (unary == clang::tok::minus)
                {
                    value = -value;
                }
                if (floatType == context.FloatTy)
                {
                    value = static_cast<double>(static_cast<float>(value));
                }
                CppConstantValue constant;
                constant.kind = CppConstantValue::Kind::Floating;
                constant.floating = value;
                return DirectMacroEvaluation{floatType.withConst(), constant};
            }
            unsigned base = 10;
            std::size_t pos = 0;
            if (isHex)
            {
                base = 16;
                pos = 2;
            }
            else if (isBin)
            {
                base = 2;
                pos = 2;
            }
            else if (spelling.size() > 1 && spelling[0] == '0' && spelling[1] >= '0' && spelling[1] <= '9')
            {
                base = 8;
                pos = 1;
            }
            const std::size_t digitStart = pos;
            std::uint64_t magnitude = 0;
            while (pos < spelling.size())
            {
                const char ch = spelling[pos];
                unsigned digit = 99;
                if (ch >= '0' && ch <= '9')
                {
                    digit = static_cast<unsigned>(ch - '0');
                }
                else if (base == 16 && ch >= 'a' && ch <= 'f')
                {
                    digit = 10U + static_cast<unsigned>(ch - 'a');
                }
                else if (base == 16 && ch >= 'A' && ch <= 'F')
                {
                    digit = 10U + static_cast<unsigned>(ch - 'A');
                }
                else
                {
                    break;
                }
                if (digit >= base)
                {
                    return std::nullopt;
                }
                if (magnitude > (std::numeric_limits<std::uint64_t>::max() - digit) / base)
                {
                    return std::nullopt;
                }
                magnitude = magnitude * base + digit;
                ++pos;
            }
            if (pos == digitStart)
            {
                return std::nullopt;
            }
            bool hasU = false;
            int lCount = 0;
            char lChar = 0;
            while (pos < spelling.size())
            {
                const char ch = spelling[pos++];
                if (ch == 'u' || ch == 'U')
                {
                    if (hasU)
                    {
                        return std::nullopt;
                    }
                    hasU = true;
                }
                else if (ch == 'l' || ch == 'L')
                {
                    if (lCount == 0)
                    {
                        lChar = ch;
                        lCount = 1;
                    }
                    else if (lCount == 1 && ch == lChar)
                    {
                        lCount = 2;
                    }
                    else
                    {
                        return std::nullopt;
                    }
                }
                else
                {
                    return std::nullopt;
                }
            }
            const clang::QualType candidatesDec[6][3] = {
                {context.IntTy, context.LongTy, context.LongLongTy},
                {context.UnsignedIntTy, context.UnsignedLongTy, context.UnsignedLongLongTy},
                {context.LongTy, context.LongLongTy, {}},
                {context.UnsignedLongTy, context.UnsignedLongLongTy, {}},
                {context.LongLongTy, {}, {}},
                {context.UnsignedLongLongTy, {}, {}},
            };
            const clang::QualType candidatesRadix[6][6] = {
                {context.IntTy, context.UnsignedIntTy, context.LongTy, context.UnsignedLongTy, context.LongLongTy,
                 context.UnsignedLongLongTy},
                {context.UnsignedIntTy, context.UnsignedLongTy, context.UnsignedLongLongTy, {}, {}, {}},
                {context.LongTy, context.UnsignedLongTy, context.LongLongTy, context.UnsignedLongLongTy, {}, {}},
                {context.UnsignedLongTy, context.UnsignedLongLongTy, {}, {}, {}, {}},
                {context.LongLongTy, context.UnsignedLongLongTy, {}, {}, {}, {}},
                {context.UnsignedLongLongTy, {}, {}, {}, {}, {}},
            };
            const int row = lCount * 2 + (hasU ? 1 : 0);
            clang::QualType chosen;
            const auto tryList = [&](const clang::QualType* list, std::size_t count)
            {
                for (std::size_t k = 0; k < count; ++k)
                {
                    if (list[k].isNull())
                    {
                        break;
                    }
                    const unsigned width = context.getIntWidth(list[k]);
                    if (width > 64)
                    {
                        continue;
                    }
                    const bool isSigned = list[k]->isSignedIntegerType();
                    const std::uint64_t maxVal = isSigned ? ((std::uint64_t{1} << (width - 1)) - 1ULL)
                                                          : (width == 64 ? std::numeric_limits<std::uint64_t>::max()
                                                                         : ((std::uint64_t{1} << width) - 1ULL));
                    if (magnitude <= maxVal)
                    {
                        chosen = list[k];
                        return;
                    }
                }
            };
            if (base == 10)
            {
                tryList(candidatesDec[row], 3);
            }
            else
            {
                tryList(candidatesRadix[row], 6);
            }
            if (chosen.isNull())
            {
                return std::nullopt;
            }
            const unsigned width = context.getIntWidth(chosen);
            const bool isSigned = chosen->isSignedIntegerType();
            const std::uint64_t mask =
                width == 64 ? std::numeric_limits<std::uint64_t>::max() : ((std::uint64_t{1} << width) - 1ULL);
            std::uint64_t bits = magnitude;
            if (unary == clang::tok::minus)
            {
                if (isSigned)
                {
                    if (magnitude == (std::uint64_t{1} << (width - 1)))
                    {
                        return std::nullopt;
                    }
                    bits = static_cast<std::uint64_t>(-static_cast<std::int64_t>(magnitude));
                }
                else
                {
                    bits = (~magnitude + 1ULL) & mask;
                }
            }
            else if (unary == clang::tok::tilde)
            {
                if (isSigned)
                {
                    bits = static_cast<std::uint64_t>(~static_cast<std::int64_t>(magnitude));
                }
                else
                {
                    bits = (~magnitude) & mask;
                }
            }
            CppConstantValue constant;
            constant.kind = CppConstantValue::Kind::Integer;
            constant.integerBits = bits;
            return DirectMacroEvaluation{chosen.withConst(), constant};
        }
        if (unary == clang::tok::unknown && context.getLangOpts().CPlusPlus &&
            (tok.is(clang::tok::kw_true) || tok.is(clang::tok::kw_false)))
        {
            CppConstantValue constant;
            constant.kind = CppConstantValue::Kind::Boolean;
            constant.boolean = tok.is(clang::tok::kw_true);
            return DirectMacroEvaluation{context.BoolTy.withConst(), constant};
        }
        if (unary == clang::tok::unknown)
        {
            if (const auto* id = tok.getIdentifierInfo())
            {
                const auto raw = id->getName();
                if (const auto found = resolved.find(std::string_view(raw.data(), raw.size())); found != resolved.end())
                {
                    return found->second;
                }
            }
        }
        return std::nullopt;
    }

    const MacroConstants& macroConstantsLocked(PendingMacroDeclarations* pendingOut = nullptr) const
    {
        if (macroConstants_)
        {
            return *macroConstants_;
        }
        macroConstants_.emplace();
        auto& preprocessor = ast_->getPreprocessor();
        const auto& sources = ast_->getSourceManager();
        std::vector<std::string> objectLike;
        // C2-02: argument-list macros and the spelling of each element. / Macros lista de argumentos y la escritura
        //     de cada elemento.
        std::vector<std::pair<std::string, std::vector<std::string>>> argumentLists;
        // C2-03: macros whose whole expansion is a brace initializer list. / Macros cuya expansion entera es una
        //     lista de inicializacion entre llaves.
        std::vector<std::string> braceInitializers;
        for (const auto& [identifier, state] : preprocessor.macros())
        {
            const auto* info = identifier ? preprocessor.getMacroInfo(identifier) : nullptr;
            // EM1: a function-like macro with an empty expansion (`#define btAssert(x)` of a release build) is a call
            //     that does nothing; its parameters are never values, so the arguments are not evaluated, as in C.
            //     / Una macro de funcion con expansion vacia es una llamada que no hace nada; sus argumentos no se
            //     evaluan, como en C.
            if (!info || info->isBuiltinMacro() || (info->getNumTokens() == 0 && !info->isFunctionLike()))
            {
                continue;
            }
            const auto location = info->getDefinitionLoc();
            if (location.isInvalid() || sources.isWrittenInBuiltinFile(location) ||
                sources.isWrittenInCommandLineFile(location) || sources.isWrittenInScratchSpace(location))
            {
                continue;
            }
            const std::string name = identifier->getName().str();
            if (name.starts_with("__nsc_"))
            {
                continue;
            }
            // T09-02: skip reserved internal system-header macros (`__...` or `_A...`) from bulk probing;
            // object-like ones remain listed in `names` so explicit on-demand evaluation (T08-04) still works.
            if (sources.isInSystemHeader(location) && name.size() >= 2 && name[0] == '_' &&
                (name[1] == '_' || (name[1] >= 'A' && name[1] <= 'Z')))
            {
                if (!info->isFunctionLike())
                {
                    macroConstants_->names.push_back({name, false, false});
                }
                continue;
            }
            if (info->isFunctionLike())
            {
                macroConstants_->names.push_back({name, true, false, macroTokenParameters(*info, preprocessor)});
            }
            // EN: C2-09. An object-like macro whose whole expansion names a function of the header
            //     (`#define compress LZ4_compress_default`) is an alias of it: a call through the macro is expanded
            //     like a function-like macro call, so C resolves the function.
            // ES: C2-09. Una macro de objeto cuya expansion entera nombra una funcion del encabezado es un alias de
            //     ella: una llamada mediante la macro se expande como una llamada a macro de funcion, asi C resuelve la
            //     funcion.
            else if (macroAliasesFunction(*info))
            {
                // MC1: an alias of a function-like macro takes the token parameters of that macro.
                const auto end = macroAliasEnd(*info, preprocessor);
                macroConstants_->names.push_back(
                    {name, true, false,
                     end.macro ? macroTokenParameters(*end.macro, preprocessor) : std::vector<unsigned>{}});
            }
            else
            {
                // EN: MC5. A macro whose expansion reaches a pragma operator is kept out of the shared probes: there
                //     the pragma would apply to every later line (diagnostic states, packing, `push_macro` and
                //     `pop_macro`, `assume_nonnull` regions, attribute stacks). Its name stays for the diagnostic,
                //     and a scalar constant is still found by the isolated evaluation of a requested name.
                if (macroExpandsToPragma(*info, preprocessor))
                {
                    macroConstants_->names.push_back({name, false, false});
                    continue;
                }
                // EN: Item 5.1. A macro that expands to a list of arguments (`"$clr.diffuse", 0, 0`) is not one
                //     value: imported as a value it was the last element of a comma expression. It stays out.
                // ES: Item 5.1. Una macro que se expande a una lista de argumentos no es un valor: importada como valor
                //     era el ultimo elemento de una expresion con comas. Queda fuera.
                int depth = 0;
                bool list = false;
                const auto sensitivity = macroLocationSensitivity(*info, preprocessor);
                const bool locationSensitive = sensitivity.site || sensitivity.function;
                bool unbalanced = false;
                // EN: Item 16.8. A macro that names __FILE__, __LINE__ or __func__ would take the location of NSC's
                //     synthetic unit, not the use site; it is not imported as a value.
                // ES: Item 16.8. Una macro que nombra __FILE__, __LINE__ o __func__ tomaria la ubicacion de la unidad
                //     sintetica de NSC, no la del sitio de uso; no se importa como valor.
                std::vector<std::string> elements(1);
                for (const auto& token : info->tokens())
                {
                    if (token.isOneOf(clang::tok::l_paren, clang::tok::l_square, clang::tok::l_brace))
                    {
                        ++depth;
                    }
                    else if (token.isOneOf(clang::tok::r_paren, clang::tok::r_square, clang::tok::r_brace))
                    {
                        if (depth == 0)
                        {
                            unbalanced = true;
                        }
                        else
                        {
                            --depth;
                        }
                    }
                    if (token.is(clang::tok::comma) && depth == 0)
                    {
                        list = true;
                        elements.emplace_back();
                        continue;
                    }
                    if (!elements.back().empty())
                    {
                        elements.back() += ' ';
                    }
                    elements.back() += preprocessor.getSpelling(token);
                }
                // Token fragments cannot be standalone values; do not let them corrupt the shared probe.
                // Los fragmentos de tokens no son valores independientes y no deben alterar el sondeo conjunto.
                if (unbalanced || depth != 0)
                {
                    macroConstants_->names.push_back({name, false, false});
                    continue;
                }
                // EN: C2-02. The elements of an argument-list macro are evaluated one by one, each as its own macro,
                //     so a call argument can stand for the whole list without taking only the last value.
                // ES: C2-02. Los elementos de una macro lista se evaluan uno por uno, cada uno como su propia macro,
                //     para que un argumento de llamada equivalga a la lista entera sin tomar solo el ultimo valor.
                if (list && !locationSensitive &&
                    std::none_of(elements.begin(), elements.end(),
                                 [](const std::string& item)
                                 {
                                     return item.empty();
                                 }))
                {
                    argumentLists.emplace_back(name, std::move(elements));
                }
                const auto& tokens = info->tokens();
                const bool braced = !tokens.empty() && tokens.front().is(clang::tok::l_brace) &&
                                    tokens.back().is(clang::tok::r_brace) && [&]
                {
                    int level = 0;
                    for (std::size_t index = 0; index < tokens.size(); ++index)
                    {
                        if (tokens[index].isOneOf(clang::tok::l_paren, clang::tok::l_square, clang::tok::l_brace))
                        {
                            ++level;
                        }
                        else if (tokens[index].isOneOf(clang::tok::r_paren, clang::tok::r_square, clang::tok::r_brace))
                        {
                            --level;
                        }
                        if (level == 0 && index + 1 != tokens.size())
                        {
                            return false;
                        }
                    }
                    return true;
                }();
                if (braced && !locationSensitive)
                {
                    braceInitializers.push_back(name);
                }
                else if (!list && !locationSensitive)
                {
                    objectLike.push_back(name);
                }
            }
        }
        // EN: C2-03. A brace initializer list has no type of its own: Clang evaluates it for each record type of the
        //     header as the compound literal `(T)M` (C) or `T M` (C++), and the pairs it accepts are imported as
        //     `<M>__nsc_init_<T>`. A NativeSharp declaration `T v = M;` uses the pair of its type.
        // ES: C2-03. Una lista entre llaves no tiene tipo propio: Clang la evalua para cada tipo record del
        //     encabezado como el literal compuesto `(T)M` (C) o `T M` (C++), y los pares que acepta se importan como
        //     `<M>__nsc_init_<T>`. Una declaracion NativeSharp `T v = M;` usa el par de su tipo.
        // EN: C3-03. An enumerator of an enum over a 128-bit integer whose value needs more than 64 bits cannot be an
        //     imported constant; in C, `#define E E` is a macro that expands to the enumerator itself, so its value
        //     reaches NativeSharp through the macro value accessor (T19-041) as a read-only 128-bit value.
        // ES: C3-03. Un enumerador de un enum sobre un entero de 128 bits cuyo valor necesita mas de 64 bits no puede
        //     ser una constante importada; en C, `#define E E` es una macro que se expande al propio enumerador, asi
        //     su valor llega a NativeSharp por la accesora de valores de macro (T19-041) como un valor de 128 bits.
        if (!ast_->getASTContext().getLangOpts().CPlusPlus)
        {
            std::string wideEnumerators;
            for (const auto* declaration : ast_->getASTContext().getTranslationUnitDecl()->decls())
            {
                if (const auto* enumeration = llvm::dyn_cast<clang::EnumDecl>(declaration);
                    enumeration && enumeration->isComplete() && !sources.isInSystemHeader(enumeration->getLocation()) &&
                    ast_->getASTContext().getTypeSize(enumeration->getIntegerType()) == 128)
                {
                    for (const auto* enumerator : enumeration->enumerators())
                    {
                        if (!preprocessor.isMacroDefined(enumerator->getName()))
                        {
                            const std::string name = enumerator->getName().str();
                            wideEnumerators += "#define " + name + " " + name + "\n";
                            objectLike.push_back(name);
                        }
                    }
                }
            }
            if (!wideEnumerators.empty())
            {
                source_ += "\n" + wideEnumerators;
            }
        }
        std::vector<std::pair<std::string, std::vector<std::pair<std::string, std::string>>>> braceCandidates;
        if (!braceInitializers.empty())
        {
            const bool cppUnit = ast_->getASTContext().getLangOpts().CPlusPlus;
            std::vector<std::pair<std::string, std::string>> types;
            for (const auto* declaration : ast_->getASTContext().getTranslationUnitDecl()->decls())
            {
                if (declaration->isImplicit() || sources.isInSystemHeader(declaration->getLocation()))
                {
                    continue;
                }
                if (const auto* alias = llvm::dyn_cast<clang::TypedefNameDecl>(declaration))
                {
                    if (alias->getUnderlyingType().getCanonicalType()->isRecordType())
                    {
                        types.emplace_back(alias->getName().str(), alias->getName().str());
                    }
                }
                else if (const auto* record = llvm::dyn_cast<clang::RecordDecl>(declaration))
                {
                    if (record->isCompleteDefinition() && record->getIdentifier())
                    {
                        types.emplace_back(record->getName().str(),
                                           cppUnit
                                               ? record->getName().str()
                                               : (record->isUnion() ? "union " : "struct ") + record->getName().str());
                    }
                }
            }
            // One candidate per NativeSharp spelling; a typedef wins over its tag (`typedef struct P {...} P;`).
            //     / Un candidato por escritura NativeSharp; un typedef gana sobre su etiqueta.
            std::map<std::string, std::string> unique;
            for (const auto& [spelled, cType] : types)
            {
                if (const auto [found, inserted] = unique.emplace(spelled, cType); !inserted && cType == spelled)
                {
                    found->second = cType;
                }
            }
            types.assign(unique.begin(), unique.end());
            source_ += '\n';
            for (const auto& name : braceInitializers)
            {
                std::vector<std::pair<std::string, std::string>> elements;
                for (const auto& [spelled, cType] : types)
                {
                    const std::string element = name + "__nsc_init_" + spelled;
                    braceElements_[element] = {cType, name};
                    objectLike.push_back(element);
                    elements.emplace_back(spelled, element);
                }
                braceCandidates.emplace_back(name, std::move(elements));
            }
            // EN: C2-03. A pair Clang rejects with an error that does not invalidate the declaration (an integer to a
            //     pointer field, -Wint-conversion) would make the whole value unit fail: one probe with a line per
            //     pair drops every pair whose line reports an error.
            // ES: C2-03. Un par que Clang rechaza con un error que no invalida la declaracion haria fallar toda la
            //     unidad de valores: un sondeo con una linea por par descarta cada par cuya linea informa un error.
            // A `#line` names the probe lines, so a preprocessed source with its own line markers maps them too.
            //     / Un `#line` nombra las lineas del sondeo, asi tambien las mapea una fuente preprocesada.
            std::string probe = source_ + "\n#line 1 \"__nsc_brace_probe\"\n";
            const unsigned firstLine = 1U;
            std::vector<std::string> ordered;
            for (const auto& [element, value] : braceElements_)
            {
                probe += "static const " + value.first + " __nsc_brace_probe_" + element + " = " + value.second + ";\n";
                ordered.push_back(element);
            }
            std::vector<CppSessionDiagnostic> probeDiagnostics;
            detail::DiagnosticCollector probeCollector(probeDiagnostics);
            auto probeArguments = detail::buildClangInvocationArguments(options_);
            probeArguments.push_back("-ferror-limit=0");
            std::set<std::string> rejected(ordered.begin(), ordered.end());
            noteSnippetSiteLocked("macro-constant-probe"); // AB0 S6 (T112)
            // AB0 V1: over the .pch of the probes when it is ready (runSourceProbeLocked).
            if (runSourceProbeLocked(probe, probeArguments, &probeCollector, &probeDiagnostics))
            {
                rejected.clear();
                for (const auto& diagnostic : probeDiagnostics)
                {
                    if (diagnostic.severity == CppSessionDiagnosticSeverity::Error && diagnostic.location &&
                        diagnostic.location->file.filename() == "__nsc_brace_probe" &&
                        diagnostic.location->line >= firstLine &&
                        diagnostic.location->line < firstLine + ordered.size())
                    {
                        rejected.insert(ordered[diagnostic.location->line - firstLine]);
                    }
                }
            }
            for (const auto& element : rejected)
            {
                braceElements_.erase(element);
                std::erase(objectLike, element);
            }
        }
        if (!argumentLists.empty())
        {
            source_ += '\n';
            for (const auto& [name, elements] : argumentLists)
            {
                for (std::size_t index = 0; index < elements.size(); ++index)
                {
                    const std::string element = name + "__nsc_arg" + std::to_string(index);
                    source_ += "#define " + element + " " + elements[index] + '\n';
                    objectLike.push_back(element);
                }
            }
        }
        std::sort(objectLike.begin(), objectLike.end());
        // EN: T19-003. A macro expansion session reports only the function-like macros; the values come from the
        //     producer's catalogue.
        // ES: T19-003. Una sesion de expansion de macros informa solo las macros de funcion; los valores vienen del
        //     catalogo del productor.
        // EN: C2-08. A macro expansion session (the consumer of a precompiled library, over the producer's macro
        //     source with the producer's options) evaluates the object-like macros too, so constants, values and
        //     argument lists reach the published templates; it reports only those (globalsSnapshot).
        // ES: C2-08. Una sesion de expansion de macros (el consumidor de una biblioteca precompilada, sobre la fuente
        //     de macros del productor con sus opciones) evalua tambien las macros de objeto, asi las constantes,
        //     valores y listas llegan a las plantillas publicadas; solo informa esas (globalsSnapshot).
        if (objectLike.empty())
        {
            return *macroConstants_;
        }
        // T09-01: directly evaluate trivial numeric/bool/alias scalar macros and trivial narrow string macros
        // from clang::MacroInfo tokens without invoking a Clang reparse.
        std::set<std::string> constants;
        std::unordered_map<std::string_view, DirectMacroEvaluation> directResolved;
        std::vector<std::string> directStringValues;
        std::vector<std::string> probeObjectLike;
        {
            auto& astContext = ast_->getASTContext();
            std::vector<std::string> pendingEval;
            pendingEval.reserve(objectLike.size());
            for (const auto& name : objectLike)
            {
                if (braceElements_.contains(name))
                {
                    probeObjectLike.push_back(name);
                    continue;
                }
                auto* id = preprocessor.getIdentifierInfo(name);
                const auto* info = id ? preprocessor.getMacroInfo(id) : nullptr;
                if (!info)
                {
                    probeObjectLike.push_back(name);
                    continue;
                }
                if (isTrivialNarrowStringMacro(*info, preprocessor))
                {
                    directStringValues.push_back(name);
                    continue;
                }
                pendingEval.push_back(name);
            }
            for (int pass = 0; pass < 4 && !pendingEval.empty(); ++pass)
            {
                std::vector<std::string> nextPending;
                bool progressed = false;
                for (const auto& name : pendingEval)
                {
                    auto* id = preprocessor.getIdentifierInfo(name);
                    const auto* info = id ? preprocessor.getMacroInfo(id) : nullptr;
                    if (!info)
                    {
                        nextPending.push_back(name);
                        continue;
                    }
                    if (auto eval = tryEvaluateTrivialMacroTokens(*info, preprocessor, astContext, directResolved))
                    {
                        const auto rawId = id->getName();
                        auto [it, inserted] =
                            directResolved.emplace(std::string_view(rawId.data(), rawId.size()), *eval);
                        if (inserted)
                        {
                            CppGlobalDeclaration value;
                            value.name = name;
                            value.qualifiedName = name;
                            value.type = describeType(eval->type, astContext);
                            value.constantValue = eval->constant;
                            value.macro = true;
                            constants.insert(name);
                            macroConstants_->constants.push_back(std::move(value));
                            progressed = true;
                        }
                    }
                    else
                    {
                        nextPending.push_back(name);
                    }
                }
                pendingEval = std::move(nextPending);
                if (!progressed)
                {
                    break;
                }
            }
            for (auto& name : pendingEval)
            {
                probeObjectLike.push_back(std::move(name));
            }
        }

        const bool cpp = ast_->getASTContext().getLangOpts().CPlusPlus;
        std::unique_ptr<clang::ASTUnit> unit;
        if (!probeObjectLike.empty())
        {
            std::string code = source_ + "\n";
            for (const auto& name : probeObjectLike)
            {
                // C2-03: a brace initializer takes the type it initializes. / Una lista entre llaves toma el tipo que
                //     inicializa.
                if (const auto brace = braceElements_.find(name); brace != braceElements_.end())
                {
                    code += "static const " + brace->second.first + " __nsc_macro_" + name + " = " +
                            brace->second.second + ";\n";
                    continue;
                }
                code += (cpp ? "constexpr auto __nsc_macro_" : "static const __auto_type __nsc_macro_") + name +
                        " = (" + name + ");\n";
            }
            std::vector<CppSessionDiagnostic> macroDiagnostics;
            detail::DiagnosticCollector collector(macroDiagnostics);
            auto arguments = detail::buildClangInvocationArguments(options_);
            arguments.push_back("-ferror-limit=0");
            noteSnippetSiteLocked("macro-constant-batch"); // AB0 S6 (T112)
            // AB0 V1: over the .pch of the probes when it is ready (runSourceProbeLocked).
            unit = runSourceProbeLocked(code, arguments, &collector, &macroDiagnostics);
            if (unit)
            {
                auto& context = unit->getASTContext();
                for (const auto* declaration : context.getTranslationUnitDecl()->decls())
                {
                    const auto* variable = llvm::dyn_cast<clang::VarDecl>(declaration);
                    if (!variable || !variable->getIdentifier() || !variable->getName().starts_with("__nsc_macro_"))
                    {
                        continue;
                    }
                    const auto constant = evaluateScalarConstant(*variable, context);
                    if (!constant)
                    {
                        continue;
                    }
                    CppGlobalDeclaration value;
                    value.name = variable->getName().drop_front(12).str();
                    value.qualifiedName = value.name;
                    value.type = describeType(variable->getType(), context);
                    value.constantValue = constant;
                    value.macro = true;
                    constants.insert(value.name);
                    macroConstants_->constants.push_back(std::move(value));
                }
            }
        }
        // T19-003: in C/C++, the values that are not scalar constants and the types.
        if (unit || !directStringValues.empty())
        {
            declareCMacroValuesAndTypes(unit.get(), probeObjectLike, directStringValues, constants, pendingOut);
        }
        const auto isDeclared = [&](std::string_view name)
        {
            return macroDeclaredValueOrType(name) || (pendingOut != nullptr && pendingOut->contains(name));
        };
        for (const auto& name : objectLike)
        {
            macroConstants_->names.push_back({name, false, constants.contains(name) || isDeclared(name)});
        }
        for (const auto& [name, elements] : braceCandidates)
        {
            CppMacroName macro{name, false, false};
            for (const auto& [spelled, element] : elements)
            {
                if (constants.contains(element) || isDeclared(element))
                {
                    macro.braceInitializerTypes.push_back(spelled);
                }
            }
            macro.constant = !macro.braceInitializerTypes.empty();
            macroConstants_->names.push_back(std::move(macro));
        }
        for (const auto& [name, elements] : argumentLists)
        {
            bool imported = true;
            for (std::size_t index = 0; index < elements.size(); ++index)
            {
                const std::string element = name + "__nsc_arg" + std::to_string(index);
                imported = imported && (constants.contains(element) || isDeclared(element));
            }
            CppMacroName macro{name, false, imported};
            macro.argumentListCount = elements.size();
            macroConstants_->names.push_back(std::move(macro));
        }
        return *macroConstants_;
    }

    // EN: T19-039. In a C unit with `_Complex T` values, the arithmetic and comparison of C on each carrier
    //     `struct __complex_T` is written as static inline C functions that convert the carrier to `T _Complex`,
    //     apply the C operator and convert the result back, so Clang decides every result (including the calls to
    //     __muldc3 and __divdc3 that C requires). The carrier is declared in the same source with the fields that
    //     synthesizeComplexCarriers would give it, so the reparsed unit keeps the same C type. NativeSharp imports
    //     `__nsc_complex_op_<Operator>__...` as the extension operator `op_<Operator>` (CppSemanticFunction) for
    //     complex and complex, complex and real T, and real T and complex, and the unary minus and plus. If Clang
    //     rejects the code, the session stays as it was.
    // ES: T19-039. En una unidad C con valores `_Complex T`, la aritmetica y la comparacion de C sobre cada portador
    //     `struct __complex_T` se escriben como funciones C static inline que convierten el portador a `T _Complex`,
    //     aplican el operador C y convierten el resultado de vuelta, asi que Clang decide cada resultado (tambien las
    //     llamadas a __muldc3 y __divdc3 que exige C). El portador se declara en la misma fuente con los campos que le
    //     daria synthesizeComplexCarriers, asi que la unidad analizada otra vez conserva el mismo tipo C. NativeSharp
    //     importa `__nsc_complex_op_<Operador>__...` como el operador de extension `op_<Operador>`
    //     (CppSemanticFunction) para complejo y complejo, complejo y real T, y real T y complejo, y los unarios menos
    //     y mas. Si Clang rechaza el codigo, la sesion queda como estaba.
    // VO1: Clang gives the vector types of a C++ unit (`__m128`, `vector_size` typedefs) built-in arithmetic:
    //     element-wise between two vectors and with a scalar splat (`5.0f * v`). Headers rely on it; DirectXMath,
    //     for one, declares no XMVECTOR operators under Clang. For each such type with a NativeSharp.Core.Numerics
    //     carrier, the unit gets inline helpers whose bodies are that built-in operation. They are published as
    //     the global `operator+`, `-`, `*`, `/` (and `&`, `|`, `^` for integer lanes), which NativeSharp imports as
    //     extension operators on the carrier. Clang compiles the bodies, so the result is the one C++ computes.
    bool adoptSyntheticDeclarations(const std::string& snippet, bool unlimitedErrors)
    {
        if (snippet.empty())
        {
            return true;
        }
        const std::string code = source_ + "\n" + snippet;
        macroWrapperDiagnostics_.clear();
        auto arguments = detail::buildClangInvocationArguments(options_);
        if (unlimitedErrors)
        {
            arguments.push_back("-ferror-limit=0");
        }
        noteSnippetSiteLocked("synthetic-declarations"); // AB0 S6 (T112)
        // EN: AB0 V1: not over the .pch of the probes, unlike the read-only units: this unit becomes ast_, and the
        //     index published from an AST whose declarations come from a .pch differs from the one published from
        //     the text (other ODR hashes of the records, another order of template specializations; measured on
        //     the Bullet and imgui sessions). The session keeps parsing the whole text here.
        // ES: AB0 V1: no sobre el .pch de los sondeos: esta unidad pasa a ser ast_, y el indice publicado desde un
        //     AST leido de un .pch difiere del publicado desde el texto (otros hashes ODR, otro orden de
        //     especializaciones). Aqui la sesion sigue analizando el texto completo.
        llvm::IntrusiveRefCntPtr<llvm::vfs::FileSystem> filesystem(llvm::vfs::createPhysicalFileSystem().release());
        if (filesystem->setCurrentWorkingDirectory(utf8(options_.workingDirectory)))
        {
            return false;
        }
        auto unit =
            detail::runClangSessionAction(code, arguments, inputPath_, utf8(options_.driverReferencePath),
                                          &macroWrapperConsumer_, std::move(filesystem), CppCancellationToken{});
        if (!unit || !unit->hasSema() || unit->getDiagnostics().hasErrorOccurred())
        {
            return false;
        }
        unit->getDiagnostics().setClient(&consumer_, false);
        ast_ = std::move(unit);
        source_ = code;
        invalidateAstCachesLocked(true);
        return true;
    }

    std::string collectCppVectorOperatorCode() const
    {
        if (!ast_ || !ast_->getASTContext().getLangOpts().CPlusPlus || options_.macroExpansionOnly)
        {
            return {};
        }
        auto& context = ast_->getASTContext();
        std::set<const clang::Type*> seen;
        std::string code;
        std::size_t index = 0;
        std::function<void(const clang::DeclContext&)> visit = [&](const clang::DeclContext& scope)
        {
            for (const auto* declaration : scope.decls())
            {
                if (const auto* nested = llvm::dyn_cast<clang::NamespaceDecl>(declaration))
                {
                    if (!nested->isAnonymousNamespace())
                    {
                        visit(*nested);
                    }
                    continue;
                }
                if (const auto* linkage = llvm::dyn_cast<clang::LinkageSpecDecl>(declaration))
                {
                    visit(*linkage);
                    continue;
                }
                const auto* alias = llvm::dyn_cast<clang::TypedefNameDecl>(declaration);
                if (!alias || alias->getName().empty() || alias->isInvalidDecl())
                {
                    continue;
                }
                const clang::QualType canonical = alias->getUnderlyingType().getCanonicalType();
                const auto* vector = canonical->getAs<clang::VectorType>();
                if (!vector || canonical.hasQualifiers() || !seen.insert(canonical.getTypePtr()).second)
                {
                    continue;
                }
                const CppType described = describeType(canonical, context);
                if (!cppVectorCarrier(described))
                {
                    continue;
                }
                const clang::QualType element = vector->getElementType().getCanonicalType();
                if (!element->isArithmeticType() || element->isBooleanType())
                {
                    continue;
                }
                const std::string type = alias->getQualifiedNameAsString();
                const std::string scalar = element.getAsString(context.getPrintingPolicy());
                std::vector<std::pair<const char*, const char*>> operators{
                    {"Addition", "+"}, {"Subtraction", "-"}, {"Multiply", "*"}, {"Division", "/"}};
                if (element->isIntegerType())
                {
                    operators.insert(operators.end(), {{"BitwiseAnd", "&"}, {"BitwiseOr", "|"}, {"ExclusiveOr", "^"}});
                }
                for (const auto& [name, token] : operators)
                {
                    const std::string prefix =
                        "inline " + type + " __vectorcall __nsc_vec_op_" + name + "__" + std::to_string(index) + "__";
                    code += prefix + "vv(" + type + " a, " + type + " b) { return a " + token + " b; }\n";
                    code += prefix + "vs(" + type + " a, " + scalar + " b) { return a " + token + " b; }\n";
                    code += prefix + "sv(" + scalar + " a, " + type + " b) { return a " + token + " b; }\n";
                }
                ++index;
            }
        };
        visit(*context.getTranslationUnitDecl());
        return code;
    }

    std::string collectCComplexOperatorCode() const
    {
        // EN: Also in the macro session of a precompiled project, which reports these functions as it reports
        //     macro wrappers (cMacroWrapper).
        // ES: Tambien en la sesion de macros de un proyecto precompilado, que informa estas funciones como informa
        //     los envoltorios de macros (cMacroWrapper).
        if (!ast_ || ast_->getASTContext().getLangOpts().CPlusPlus)
        {
            return {};
        }
        auto& context = ast_->getASTContext();
        std::string code;
        std::vector<std::pair<std::string, std::string>> carriers;
        for (const auto* declaration : context.getTranslationUnitDecl()->decls())
        {
            const auto* record = llvm::dyn_cast<clang::RecordDecl>(declaration);
            if (!record || !record->getIdentifier() || !record->getName().starts_with("__complex_") ||
                !record->isCompleteDefinition() || record->field_empty())
            {
                continue;
            }
            const clang::QualType element = record->field_begin()->getType();
            if (complexCarrierRecord(context, element) != record || complexCarrierName(element) != record->getName())
            {
                continue;
            }
            const std::string name = record->getName().str();
            const std::string real = element.getUnqualifiedType().getAsString();
            const std::string carrier = "struct " + name;
            const std::string in = "__nsc_cx_in_" + name, out = "__nsc_cx_out_" + name;
            code += carrier + " { " + real + " real; " + real + " imag; };\n";
            code += "static inline " + real + " _Complex " + in + "(" + carrier + " v) { " + real +
                    " _Complex r; __real__ r = v.real; __imag__ r = v.imag; return r; }\n";
            code += "static inline " + carrier + " " + out + "(" + real + " _Complex v) { " + carrier +
                    " r; r.real = __real__ v; r.imag = __imag__ v; return r; }\n";
            const auto function = [&](const std::string& result, const std::string& op, const std::string& shape,
                                      const std::string& parameters, const std::string& body)
            {
                code += "static inline " + result + " __nsc_complex_op_" + op + "__" + name + "__" + shape + "(" +
                        parameters + ") { return " + body + "; }\n";
            };
            for (const auto& [op, token] :
                 {std::pair{"Addition", "+"}, {"Subtraction", "-"}, {"Multiply", "*"}, {"Division", "/"}})
            {
                function(carrier, op, "cc", carrier + " a, " + carrier + " b",
                         out + "(" + in + "(a) " + token + " " + in + "(b))");
                function(carrier, op, "cr", carrier + " a, " + real + " b", out + "(" + in + "(a) " + token + " b)");
                function(carrier, op, "rc", real + " a, " + carrier + " b", out + "(a " + token + " " + in + "(b))");
            }
            for (const auto& [op, token] : {std::pair{"Equality", "=="}, {"Inequality", "!="}})
            {
                function("_Bool", op, "cc", carrier + " a, " + carrier + " b", in + "(a) " + token + " " + in + "(b)");
                function("_Bool", op, "cr", carrier + " a, " + real + " b", in + "(a) " + token + " b");
                function("_Bool", op, "rc", real + " a, " + carrier + " b",
                         std::string("a ") + token + " " + in + "(b)");
            }
            // EN: T19-039. `a op= b` as C evaluates it: the target once, through its address.
            // ES: T19-039. `a op= b` como lo evalua C: el destino una vez, por su direccion.
            for (const char* op : {"Addition", "Subtraction", "Multiply", "Division"})
            {
                const std::string base = std::string("__nsc_complex_op_") + op + "__" + name;
                code += "static inline " + carrier + " __nsc_complex_as_" + op + "__" + name + "__cc(" + carrier +
                        "* a, " + carrier + " b) { *a = " + base + "__cc(*a, b); return *a; }\n";
                code += "static inline " + carrier + " __nsc_complex_as_" + op + "__" + name + "__cr(" + carrier +
                        "* a, " + real + " b) { *a = " + base + "__cr(*a, b); return *a; }\n";
            }
            function(carrier, "UnaryNegation", "c", carrier + " a", out + "(-" + in + "(a))");
            function(carrier, "UnaryPlus", "c", carrier + " a", out + "(+" + in + "(a))");
            // EN: T19-039. The C conversions to this carrier: from each standard real type and from each other
            //     carrier (`(T _Complex)v`). NativeSharp admits implicitly only those whose element conversion it
            //     admits implicitly between real types (CComplexConversion.h).
            // ES: T19-039. Las conversiones C a este portador: desde cada tipo real estandar y desde cada otro portador
            //     (`(T _Complex)v`). NativeSharp admite implicitamente solo aquellas cuya conversion de elemento admite
            //     implicitamente entre tipos reales (CComplexConversion.h).
            for (const char* source :
                 {"char", "signed char", "unsigned char", "short", "unsigned short", "int", "unsigned int", "long",
                  "unsigned long", "long long", "unsigned long long", "float", "double", "long double", "_Bool"})
            {
                std::string suffix = source;
                std::replace(suffix.begin(), suffix.end(), ' ', '_');
                code += "static inline " + carrier + " __nsc_complex_cv__" + name + "__" + suffix + "(" + source +
                        " v) { return " + out + "((" + real + " _Complex)v); }\n";
            }
            carriers.push_back({name, real});
        }
        // T19-039: between two carriers. / Entre dos portadores.
        for (const auto& [target, targetReal] : carriers)
        {
            for (const auto& [source, sourceReal] : carriers)
            {
                if (target != source)
                {
                    code += "static inline struct " + target + " __nsc_complex_cv__" + target + "__" + source +
                            "(struct " + source + " v) { return __nsc_cx_out_" + target + "((" + targetReal +
                            " _Complex)__nsc_cx_in_" + source + "(v)); }\n";
                }
            }
        }
        return code;
    }

    // EN: L-057. A C function the header declares without a definition that Clang knows as a builtin which is not a
    //     library function (`void __debugbreak(void);` of MSVC intrin.h, `__fastfail`, `_ReturnAddress`) has no
    //     symbol to link: C code calling it gets the instruction Clang generates. Each one gets a C `static inline`
    //     wrapper `__nsc_builtin__<name>` that calls it, so Clang generates that code; NativeSharp imports the wrapper
    //     under the builtin's name and links it by its own C name, as a macro wrapper (cMacroWrapper). A variadic
    //     builtin, or a set of wrappers that Clang rejects, keeps the session as it was.
    // ES: L-057. Una funcion C que el encabezado declara sin definicion y que Clang conoce como builtin que no es
    //     funcion de biblioteca no tiene simbolo que enlazar. Cada una recibe un envoltorio C `static inline`
    //     `__nsc_builtin__<nombre>` que la llama; NativeSharp lo importa con el nombre del builtin.
    std::vector<std::pair<std::string, std::string>> collectCBuiltinWrapperCandidates() const
    {
        if (!ast_ || ast_->getASTContext().getLangOpts().CPlusPlus)
        {
            return {};
        }
        auto& context = ast_->getASTContext();
        clang::PrintingPolicy policy(context.getLangOpts());
        policy.SuppressTagKeyword = false;
        std::set<std::string> declared, implicit;
        std::vector<std::pair<std::string, std::string>> declaredWrappers, implicitWrappers;
        // One wrapper: `static inline R __nsc_builtin__<name>(P0 __nsc_a0, ...) { return <name>(__nsc_a0, ...); }`.
        const auto wrapper = [&](const std::string& name, const clang::FunctionProtoType& type)
        {
            std::string parameters, arguments;
            for (unsigned index = 0; index < type.getNumParams(); ++index)
            {
                const std::string parameter = "__nsc_a" + std::to_string(index);
                std::string spelled;
                llvm::raw_string_ostream stream(spelled);
                // BI1: the canonical type, which needs no declaration of the unit (`__size_t`). / El tipo canonico.
                type.getParamType(index).getCanonicalType().print(stream, policy, parameter);
                parameters += (index ? ", " : "") + spelled;
                arguments += (index ? ", " : "") + parameter;
            }
            if (parameters.empty())
            {
                parameters = "void";
            }
            std::string head;
            llvm::raw_string_ostream headStream(head);
            type.getReturnType().getCanonicalType().print(headStream, policy,
                                                          "__nsc_builtin__" + name + "(" + parameters + ")");
            return "static inline " + head + " { " + (type.getReturnType()->isVoidType() ? "" : "return ") + name +
                   "(" + arguments + "); }\n";
        };
        const auto plainBuiltin = [&](unsigned builtin, const std::string& name)
        {
            return builtin != 0 && !context.BuiltinInfo.isLibFunction(builtin) &&
                   !context.BuiltinInfo.isPredefinedLibFunction(builtin) && !name.starts_with("__builtin");
        };
        std::set<std::string> functionNames;
        for (const auto* declaration : context.getTranslationUnitDecl()->decls())
        {
            const auto* function = llvm::dyn_cast<clang::FunctionDecl>(declaration);
            if (!function || !function->getIdentifier())
            {
                continue;
            }
            const std::string name = function->getName().str();
            functionNames.insert(name);
            const auto* type = function->getType()->getAs<clang::FunctionProtoType>();
            if (!type || type->isVariadic() || function->isDefined() || !plainBuiltin(function->getBuiltinID(), name) ||
                !declared.insert(name).second)
            {
                continue;
            }
            declaredWrappers.emplace_back(name, wrapper(name, *type));
        }
        // EN: BI1. A builtin C code may call with no declaration: Clang knows `__rdtsc` and the Microsoft intrinsics
        //     as builtins of the target and the language, and its MSVC `intrin.h` declares many of them nowhere.
        //     Every such builtin the unit does not declare, that is not a library function nor spelled
        //     `__builtin...`, whose header (when it names one) the unit includes, whose required target features the
        //     target has and whose prototype is fixed gets the same wrapper, from the builtin's own prototype.
        std::set<std::string> includedHeaders;
        const clang::SourceManager& sources = ast_->getSourceManager();
        for (auto file = sources.fileinfo_begin(); file != sources.fileinfo_end(); ++file)
        {
            includedHeaders.insert(llvm::sys::path::filename(file->first.getName()).lower());
        }
        const llvm::StringMap<bool>& features = context.getTargetInfo().getTargetOpts().FeatureMap;
        for (const auto& entry : context.Idents)
        {
            const clang::IdentifierInfo* identifier = entry.getValue();
            const unsigned builtin = identifier != nullptr ? identifier->getBuiltinID() : 0;
            const std::string name = entry.getKey().str();
            if (!plainBuiltin(builtin, name) || context.BuiltinInfo.hasCustomTypechecking(builtin) ||
                functionNames.contains(name))
            {
                continue;
            }
            const char* header = context.BuiltinInfo.getHeaderName(builtin);
            if (header != nullptr && *header != '\0' && !includedHeaders.contains(llvm::StringRef(header).lower()))
            {
                continue;
            }
            const char* required = context.BuiltinInfo.getRequiredFeatures(builtin);
            if (required != nullptr && *required != '\0' &&
                !clang::Builtin::evaluateRequiredTargetFeatures(required, features))
            {
                continue;
            }
            clang::ASTContext::GetBuiltinTypeError error = clang::ASTContext::GE_None;
            const clang::QualType type = context.GetBuiltinType(builtin, error);
            const auto* prototype = type.isNull() ? nullptr : type->getAs<clang::FunctionProtoType>();
            if (error != clang::ASTContext::GE_None || prototype == nullptr || prototype->isVariadic() ||
                !implicit.insert(name).second)
            {
                continue;
            }
            implicitWrappers.emplace_back(name, wrapper(name, *prototype));
        }
        std::vector<std::pair<std::string, std::string>> wrappers = std::move(declaredWrappers);
        wrappers.insert(wrappers.end(), implicitWrappers.begin(), implicitWrappers.end());
        return wrappers;
    }

    void adoptCBuiltinWrappersWithRejection(std::vector<std::pair<std::string, std::string>> wrappers)
    {
        if (!ast_ || wrappers.empty())
        {
            return;
        }
        const clang::SourceManager& sources = ast_->getSourceManager();
        const std::size_t firstWrapperLine =
            static_cast<std::size_t>(std::count(source_.begin(), source_.end(), '\n')) + 2U;
        std::filesystem::path mainFile = std::filesystem::path(inputPath_).filename();
        if (const auto entry = sources.getFileEntryRefForID(sources.getMainFileID()))
        {
            mainFile = std::filesystem::path(entry->getName().str()).filename();
        }
        for (int round = 0; round < 6 && !wrappers.empty(); ++round)
        {
            std::string code;
            std::set<std::string> names;
            for (const auto& [name, line] : wrappers)
            {
                code += line;
                names.insert(name);
            }
            if (adoptSyntheticDeclarations(code, true))
            {
                builtinWrapped_ = std::move(names);
                return;
            }
            std::set<std::size_t> rejected;
            for (const auto& diagnostic : macroWrapperDiagnostics_)
            {
                if (diagnostic.severity != CppSessionDiagnosticSeverity::Error &&
                    diagnostic.severity != CppSessionDiagnosticSeverity::Fatal)
                {
                    continue;
                }
                if (diagnostic.location && diagnostic.location->file.filename() == mainFile &&
                    diagnostic.location->line >= firstWrapperLine &&
                    diagnostic.location->line - firstWrapperLine < wrappers.size())
                {
                    rejected.insert(diagnostic.location->line - firstWrapperLine);
                }
            }
            if (rejected.empty())
            {
                return;
            }
            std::vector<std::pair<std::string, std::string>> kept;
            for (std::size_t index = 0; index < wrappers.size(); ++index)
            {
                if (!rejected.contains(index))
                {
                    kept.push_back(wrappers[index]);
                }
            }
            wrappers = std::move(kept);
        }
    }

    // L-057: the builtins that have a wrapper. / Los builtins que tienen envoltorio.
    std::set<std::string> builtinWrapped_;

    // T19-003: whether a C macro has a declared value or type. / Si una macro C tiene un valor o tipo declarado.
    bool macroDeclaredValueOrType(std::string_view name) const
    {
        for (const auto& [storage, macro] : macroOfStorage_)
        {
            if (macro == name)
            {
                return true;
            }
        }
        for (const auto& [type, macro] : macroOfType_)
        {
            if (macro == name)
            {
                return true;
            }
        }
        for (const auto& [accessor, macro] : macroOfAccessor_)
        {
            if (macro.first == name)
            {
                return true;
            }
        }
        return false;
    }

    // EN: T19-003. A C or C++ object-like macro whose expansion is a constant initializer of pointer, record or
    //     complex type (a string decays to `char*`) gets a constant `static const __auto_type __nsc_macro_value_X =
    //     (X);` (in C++ `inline const auto`), and one whose expansion names a type a typedef
    //     `typedef X __nsc_macro_type_X;`.
    //     Clang checks each one in a separate analysis; the accepted ones are appended to the source and the
    //     reparsed translation unit replaces the session's. They are imported under the macro's name
    //     (cMacroStorage, and the alias name). Any other macro stays unimported, with its reason.
    // ES: T19-003. Una macro de objeto C o C++ cuya expansion es un inicializador constante de tipo puntero, record
    //     o complejo (una cadena decae a `char*`) recibe una constante (en C++ `inline const auto`), y una cuya
    //     expansion nombra un tipo,
    //     un typedef. Clang comprueba cada una en un analisis aparte; las aceptadas se anaden a la fuente y la
    //     unidad analizada otra vez reemplaza la de la sesion. Se importan con el nombre de la macro (cMacroStorage,
    //     y el nombre del alias). Cualquier otra macro sigue sin importarse, con su motivo.
    void declareCMacroValuesAndTypes(clang::ASTUnit* probe, const std::vector<std::string>& objectLike,
                                     const std::vector<std::string>& directStringValues,
                                     const std::set<std::string>& constants,
                                     PendingMacroDeclarations* pendingOut = nullptr) const
    {
        const bool cpp = ast_->getASTContext().getLangOpts().CPlusPlus;
        std::vector<std::string> values = directStringValues;
        if (probe)
        {
            auto& probeContext = probe->getASTContext();
            for (const auto* declaration : probeContext.getTranslationUnitDecl()->decls())
            {
                const auto* variable = llvm::dyn_cast<clang::VarDecl>(declaration);
                if (!variable || !variable->getIdentifier() || !variable->getName().starts_with("__nsc_macro_"))
                {
                    continue;
                }
                const std::string name = variable->getName().drop_front(12).str();
                const auto* initializer = variable->getInit();
                const auto type = variable->getType();
                if (constants.contains(name) || variable->isInvalidDecl() || !initializer ||
                    initializer->containsErrors() || type->isArrayType() || type->isFunctionType() ||
                    !(type->isPointerType() || type->isRecordType() || type->isAnyComplexType()) ||
                    !initializer->isConstantInitializer(probeContext, false))
                {
                    continue;
                }
                values.push_back(name);
            }
        }
        std::unordered_set<std::string_view> valueSet(values.begin(), values.end());
        std::vector<std::string> types;
        {
            std::string typedefSnippet;
            for (const auto& name : objectLike)
            {
                if (!constants.contains(name) && !valueSet.contains(name))
                {
                    typedefSnippet += "typedef " + name + " __nsc_macro_type_" + name + ";\n";
                }
            }
            if (!typedefSnippet.empty())
            {
                const std::string code = source_ + "\n" + typedefSnippet;
                std::vector<CppSessionDiagnostic> typeDiagnostics;
                detail::DiagnosticCollector collector(typeDiagnostics);
                auto arguments = detail::buildClangInvocationArguments(options_);
                arguments.push_back("-ferror-limit=0");
                // AB0 V1: over the .pch of the probes when it is ready (runSourceProbeLocked).
                std::unique_ptr<clang::ASTUnit> unit =
                    runSourceProbeLocked(code, arguments, &collector, &typeDiagnostics);
                // EN: T19-003. Clang keeps a typedef valid after some errors on its line, such as the implicit `int`
                //     of `typedef __declspec(dllimport) T;`; one with an error on its appended line is not a type.
                // ES: T19-003. Clang conserva valido un typedef tras algunos errores en su linea, como el `int`
                //     implicito de `typedef __declspec(dllimport) T;`; uno con un error en su linea anadida no es un
                //     tipo.
                const auto sourceLines = static_cast<unsigned>(std::count(source_.begin(), source_.end(), '\n')) + 1;
                std::set<unsigned> errorLines;
                if (unit)
                {
                    const auto& typeSources = unit->getSourceManager();
                    const auto mainFile = typeSources.getFileEntryRefForID(typeSources.getMainFileID());
                    const auto mainName = mainFile ? std::filesystem::path(mainFile->getName().str()).filename()
                                                   : std::filesystem::path();
                    for (const auto& diagnostic : typeDiagnostics)
                    {
                        if ((diagnostic.severity == CppSessionDiagnosticSeverity::Error ||
                             diagnostic.severity == CppSessionDiagnosticSeverity::Fatal) &&
                            diagnostic.location && diagnostic.location->line > sourceLines &&
                            diagnostic.location->file.filename() == mainName)
                        {
                            errorLines.insert(diagnostic.location->line);
                        }
                    }
                }
                if (unit)
                {
                    for (const auto* declaration : unit->getASTContext().getTranslationUnitDecl()->decls())
                    {
                        const auto* alias = llvm::dyn_cast<clang::TypedefDecl>(declaration);
                        if (!alias || !alias->getIdentifier() || !alias->getName().starts_with("__nsc_macro_type_") ||
                            alias->isInvalidDecl() || alias->getUnderlyingType()->containsErrors())
                        {
                            continue;
                        }
                        if (errorLines.contains(unit->getSourceManager().getPresumedLineNumber(alias->getLocation())))
                        {
                            continue;
                        }
                        types.push_back(alias->getName().drop_front(17).str());
                    }
                }
            }
        }
        // EN: T19-041. In C, any other macro whose expansion is an lvalue gets an accessor that returns `&(M)`, and
        //     one whose expansion is a value an accessor that keeps it in a static variable and returns that
        //     address (NativeSharp reads it at once; it does not link the CRT's TLS): each access evaluates the
        //     expansion, as in C. Each form is checked in a separate analysis; a function designator stays
        //     unimported.
        // ES: T19-041. En C, cualquier otra macro cuya expansion es un lvalue recibe una accesora que devuelve
        //     `&(M)`, y una cuya expansion es un valor una accesora que lo guarda en una variable static y devuelve
        //     esa direccion (NativeSharp la lee enseguida; no enlaza el TLS del CRT): cada acceso evalua la
        //     expansion, como en C. Cada forma se comprueba en un analisis aparte; un designador de funcion sigue
        //     sin importarse.
        std::vector<std::pair<std::string, bool>> accessors;
        if (!cpp)
        {
            std::unordered_set<std::string_view> typeSet(types.begin(), types.end());
            std::vector<std::string> pending;
            for (const auto& name : objectLike)
            {
                if (!constants.contains(name) && !valueSet.contains(name) && !typeSet.contains(name))
                {
                    pending.push_back(name);
                }
            }
            for (const bool lvalue : {true, false})
            {
                if (pending.empty())
                {
                    break;
                }
                std::string code = source_ + "\n";
                for (const auto& name : pending)
                {
                    code += macroAccessorSource(name, lvalue);
                }
                const auto accepted = acceptedMacroAccessors(code, lvalue ? "__nsc_macro_ref_" : "__nsc_macro_get_");
                std::vector<std::string> rest;
                for (const auto& name : pending)
                {
                    if (accepted.contains(name))
                    {
                        accessors.emplace_back(name, lvalue);
                    }
                    else
                    {
                        rest.push_back(name);
                    }
                }
                pending = std::move(rest);
            }
        }
        if (values.empty() && types.empty() && accessors.empty())
        {
            return;
        }
        // EN: T19-003. In C++ the value is an inline variable of the global namespace, defined wherever it is used.
        // ES: T19-003. En C++ el valor es una variable inline del namespace global, definida donde se usa.
        std::string snippet;
        for (const auto& name : values)
        {
            if (const auto brace = braceElements_.find(name); brace != braceElements_.end())
            {
                snippet += std::string(cpp ? "inline const " : "static const ") + brace->second.first +
                           " __nsc_macro_value_" + name + " = " + brace->second.second + ";\n";
                continue;
            }
            snippet += std::string(cpp ? "inline const auto" : "static const __auto_type") + " __nsc_macro_value_" +
                       name + " = (" + name + ");\n";
        }
        for (const auto& name : types)
        {
            snippet += "typedef " + name + " __nsc_macro_type_" + name + ";\n";
        }
        for (const auto& [name, lvalue] : accessors)
        {
            snippet += macroAccessorSource(name, lvalue);
        }
        if (pendingOut != nullptr)
        {
            pendingOut->code = std::move(snippet);
            pendingOut->values = std::move(values);
            pendingOut->types = std::move(types);
            pendingOut->accessors = std::move(accessors);
            return;
        }
        const std::string code = source_ + "\n" + snippet;
        llvm::IntrusiveRefCntPtr<llvm::vfs::FileSystem> filesystem(llvm::vfs::createPhysicalFileSystem().release());
        if (filesystem->setCurrentWorkingDirectory(utf8(options_.workingDirectory)))
        {
            return;
        }
        macroWrapperDiagnostics_.clear();
        auto unit = detail::runClangSessionAction(code, detail::buildClangInvocationArguments(options_), inputPath_,
                                                  utf8(options_.driverReferencePath), &macroWrapperConsumer_,
                                                  std::move(filesystem), CppCancellationToken{});
        if (!unit || !unit->hasSema() || unit->getDiagnostics().hasErrorOccurred())
        {
            return;
        }
        unit->getDiagnostics().setClient(&consumer_, false);
        ast_ = std::move(unit);
        source_ = code;
        invalidateAstCachesLocked(true);
        if (cpp)
        {
            instantiateNamedSpecializations(ast_->getASTContext(), postParseSema());
        }
        synthesizeComplexCarriers(ast_->getASTContext());
        for (const auto& name : values)
        {
            macroOfStorage_.emplace("__nsc_macro_value_" + name, name);
        }
        for (const auto& name : types)
        {
            macroOfType_.emplace("__nsc_macro_type_" + name, name);
        }
        for (const auto& [name, lvalue] : accessors)
        {
            macroOfAccessor_.emplace((lvalue ? "__nsc_macro_ref_" : "__nsc_macro_get_") + name,
                                     std::make_pair(name, lvalue));
        }
        invalidateAstCachesLocked(false);
    }

    // EN: T19-041. The C accessor of a macro that is not a constant, on one line.
    // ES: T19-041. La accesora C de una macro que no es constante, en una linea.
    static std::string macroAccessorSource(const std::string& name, bool lvalue)
    {
        if (lvalue)
        {
            return "static inline __typeof__(" + name + ")* __nsc_macro_ref_" + name + "(void) { return &(" + name +
                   "); }\n";
        }
        const std::string type = "__typeof__((0, (" + name + ")))";
        // EN: C2-07. The value is written to storage the caller provides (its own stack slot), so concurrent reads
        //     from several threads never share a static variable; each read evaluates the expansion, as in C.
        // ES: C2-07. El valor se escribe en almacenamiento que aporta quien llama (su propio espacio de pila), asi
        //     las lecturas concurrentes de varios hilos nunca comparten una variable static; cada lectura evalua la
        //     expansion, como en C.
        return "static inline " + type + "* __nsc_macro_get_" + name + "(" + type + "* __nsc_out) { *__nsc_out = (" +
               name + "); return __nsc_out; }\n";
    }

    // EN: T19-041. The macros whose accessor (named `prefix` and the macro) Clang accepts in `code` without an error
    //     on its line, and that do not return the address of a function.
    // ES: T19-041. Las macros cuya accesora (con nombre `prefix` y la macro) Clang acepta en `code` sin un error en
    //     su linea, y que no devuelven la direccion de una funcion.
    std::set<std::string> acceptedMacroAccessors(const std::string& code, std::string_view prefix) const
    {
        std::set<std::string> accepted;
        std::vector<CppSessionDiagnostic> probeDiagnostics;
        detail::DiagnosticCollector collector(probeDiagnostics);
        auto arguments = detail::buildClangInvocationArguments(options_);
        arguments.push_back("-ferror-limit=0");
        // AB0 V1: over the .pch of the probes when it is ready (runSourceProbeLocked).
        auto unit = runSourceProbeLocked(code, arguments, &collector, &probeDiagnostics);
        if (!unit)
        {
            return accepted;
        }
        const auto sourceLines = static_cast<unsigned>(std::count(source_.begin(), source_.end(), '\n')) + 1;
        const auto& sources = unit->getSourceManager();
        const auto mainFile = sources.getFileEntryRefForID(sources.getMainFileID());
        const auto mainName =
            mainFile ? std::filesystem::path(mainFile->getName().str()).filename() : std::filesystem::path();
        std::set<unsigned> errorLines;
        for (const auto& diagnostic : probeDiagnostics)
        {
            if ((diagnostic.severity == CppSessionDiagnosticSeverity::Error ||
                 diagnostic.severity == CppSessionDiagnosticSeverity::Fatal) &&
                diagnostic.location && diagnostic.location->line > sourceLines &&
                diagnostic.location->file.filename() == mainName)
            {
                errorLines.insert(diagnostic.location->line);
            }
        }
        for (const auto* declaration : unit->getASTContext().getTranslationUnitDecl()->decls())
        {
            const auto* function = llvm::dyn_cast<clang::FunctionDecl>(declaration);
            if (!function || !function->getIdentifier() || !function->getName().starts_with(prefix) ||
                function->isInvalidDecl() || !function->hasBody() || function->getReturnType()->containsErrors() ||
                !function->getReturnType()->isPointerType() ||
                function->getReturnType()->getPointeeType()->isFunctionType() ||
                function->getReturnType()->getPointeeType()->isVoidType() ||
                errorLines.contains(sources.getPresumedLineNumber(function->getLocation())))
            {
                continue;
            }
            accepted.insert(function->getName().drop_front(prefix.size()).str());
        }
        return accepted;
    }

    // EN: T19-003. A call from NativeSharp to a C function-like macro of the header (not of the system, the
    //     compiler or the command line) is expanded by Clang inside a static inline wrapper whose parameters
    //     have the types of the call's arguments: `static inline __typeof__(M(a, b)) w(A a, B b) { return M(a, b); }`,
    //     or, when the expansion is not an expression, `static inline void w(A a, B b) { M(a, b); }`. An lvalue
    //     argument (`ref x`) is passed by address and expanded as `(*p)`, so the macro can assign it. Each argument
    //     is evaluated once, as in a call. The source is reparsed with the wrapper and the new translation unit
    //     replaces the session's; the wrapper is then imported under the macro's name (cMacroWrapper). A wrapper
    //     Clang rejects leaves the session as it was and returns Clang's diagnostics. The caller holds the mutex.
    // ES: T19-003. Una llamada desde NativeSharp a una macro de funcion C del encabezado (no del sistema, el
    //     compilador o la linea de ordenes) la expande Clang dentro de un envoltorio static inline cuyos parametros
    //     tienen los tipos de los argumentos de la llamada, o, si la expansion no es una expresion, uno que
    //     devuelve void. Un argumento lvalue (`ref x`) se pasa por direccion y se expande como `(*p)`, asi la macro
    //     puede asignarlo. Cada argumento se evalua una vez, como en una llamada. La fuente se analiza otra vez con
    //     el envoltorio y la nueva unidad reemplaza la de la sesion; el envoltorio se importa con el nombre de la
    //     macro (cMacroWrapper). Un envoltorio que Clang rechaza deja la sesion como estaba y devuelve los
    //     diagnosticos de Clang. Quien llama tiene el mutex.
    // C2-09: whether an object-like macro expands to exactly the name of a function the session declares. / Si una
    //     macro de objeto se expande exactamente al nombre de una funcion que declara la sesion.
    // MC1: the name may also reach the function, or a function-like macro, through other object-like macros whose
    //     whole expansion is one name, as the C preprocessor rescans each replacement.
    bool macroAliasesFunction(const clang::MacroInfo& info) const
    {
        if (info.isFunctionLike())
        {
            return false;
        }
        const auto end = macroAliasEnd(info, ast_->getPreprocessor());
        if (end.macro)
        {
            return true;
        }
        const auto* identifier = end.name;
        if (!identifier)
        {
            return false;
        }
        auto& context = ast_->getASTContext();
        const auto found = context.getTranslationUnitDecl()->lookup(clang::DeclarationName(identifier));
        return std::any_of(found.begin(), found.end(),
                           [](const clang::NamedDecl* declaration)
                           {
                               return llvm::isa<clang::FunctionDecl>(declaration);
                           });
    }

    // EN: MC1. Where an object-like alias leads. `macro` is the first function-like macro the chain reaches;
    //     `name` is the final name when it is not a macro. Both are null when an expansion in the chain is not
    //     exactly one name, or when the chain comes back to a macro it already passed (C does not expand a macro
    //     inside its own expansion).
    struct MacroAliasEnd
    {
        const clang::MacroInfo* macro = nullptr;
        const clang::IdentifierInfo* name = nullptr;
    };

    static MacroAliasEnd macroAliasEnd(const clang::MacroInfo& info, clang::Preprocessor& preprocessor)
    {
        MacroAliasEnd result;
        std::set<const clang::MacroInfo*> visited;
        const clang::MacroInfo* current = &info;
        while (!current->isFunctionLike() && current->getNumTokens() == 1 && visited.insert(current).second)
        {
            const auto& token = current->tokens().front();
            const auto* identifier = token.getIdentifierInfo();
            if (!identifier || !token.is(clang::tok::identifier))
            {
                return result;
            }
            const clang::MacroInfo* next = preprocessor.getMacroInfo(identifier);
            if (!next || next->isBuiltinMacro())
            {
                result.name = identifier;
                return result;
            }
            if (next->isFunctionLike())
            {
                result.macro = next;
                return result;
            }
            current = next;
        }
        return result;
    }

    static bool macroBodyUsesSizeofOrTypeof(const clang::MacroInfo& info)
    {
        for (const auto& token : info.tokens())
        {
            if (token.isOneOf(clang::tok::hash, clang::tok::hashhash, clang::tok::kw_sizeof, clang::tok::kw_typeof,
                              clang::tok::kw_alignof, clang::tok::kw__Alignof))
            {
                return true;
            }
            if (const auto* id = token.getIdentifierInfo())
            {
                const auto spelled = id->getName();
                if (spelled == "sizeof" || spelled == "typeof" || spelled == "__typeof" || spelled == "__typeof__" ||
                    spelled == "__FILE__" || spelled == "__LINE__" || spelled == "__FUNCTION__")
                {
                    return true;
                }
            }
        }
        return false;
    }

    struct AcceptedMacroWrapper
    {
        std::string wrapperName;
        std::string macroName;
        std::string snippet;
        std::vector<bool> references;
        CppFunctionDeclaration declaration;
    };

    bool registerAcceptedMacroWrapperLocked(clang::ASTUnit& unit, const clang::FunctionDecl& function,
                                            const std::string& key, const std::string& wrapperName,
                                            const std::string& macroName, const std::string& snippet,
                                            std::vector<bool> references) const
    {
        auto& unitContext = unit.getASTContext();
        std::unique_ptr<clang::MangleContext> mangler(createSessionMangleContext(unitContext));
        std::set<const clang::FunctionDecl*> seen;
        std::vector<CppFunctionDeclaration> collected;
        llvm::LLVMContext llvmContext;
        std::unique_ptr<clang::CodeGenerator> ownedGenerator;
        bool generatorAttempted = false;
        const std::function<clang::CodeGenerator*()> ensureGenerator = [&]() -> clang::CodeGenerator*
        {
            if (!generatorAttempted)
            {
                generatorAttempted = true;
                ownedGenerator = clang::CreateLLVMCodeGen(
                    unit.getDiagnostics(), "nsc.macro.extract", unit.getVirtualFileSystemPtr(),
                    unit.getHeaderSearchOpts(), unit.getPreprocessorOpts(), unit.getCodeGenOpts(), llvmContext);
                if (ownedGenerator)
                {
                    ownedGenerator->Initialize(unitContext);
                }
            }
            return ownedGenerator.get();
        };
        collectSingleFreeFunction(&function, unitContext, *mangler, ensureGenerator, seen, collected, nullptr);
        if (collected.empty())
        {
            return false;
        }
        CppFunctionDeclaration decl = std::move(collected.back());
        for (std::size_t idx = 0; idx < decl.parameters.size() && idx < references.size(); ++idx)
        {
            decl.parameters[idx].cMacroReference = references[idx];
        }
        decl.cMacroWrapper = wrapperName;
        decl.name = macroName;
        decl.qualifiedName = macroName;
        const std::size_t slotIndex = acceptedMacroWrappers_.size();
        if (decl.externalSymbol && !decl.externalSymbol->empty())
        {
            acceptedMacroWrapperByExternalSymbol_.emplace(*decl.externalSymbol, slotIndex);
        }
        acceptedMacroWrapperNames_.insert(wrapperName);
        acceptedMacroWrappers_.push_back(
            AcceptedMacroWrapper{wrapperName, macroName, snippet, references, std::move(decl)});
        macroWrapperByCall_.emplace(key, wrapperName);
        macroOfWrapper_.emplace(wrapperName, macroName);
        macroWrapperReferences_.emplace(wrapperName, std::move(references));
        lastMutation_.macroWrappers.push_back(wrapperName);
        cache_.freeFunctions.reset();
        return true;
    }

    static bool checkWrapperStringified(const clang::FunctionDecl& function)
    {
        bool stringified = false;
        const std::function<void(const clang::Stmt*)> visit = [&](const clang::Stmt* statement)
        {
            if (!statement || stringified)
            {
                return;
            }
            if (const auto* literal = llvm::dyn_cast<clang::StringLiteral>(statement);
                literal && literal->getCharByteWidth() == 1 && literal->getString().contains("__nsc_a"))
            {
                stringified = true;
            }
            for (const auto* child : statement->children())
            {
                visit(child);
            }
        };
        visit(function.getBody());
        return stringified;
    }

    static std::optional<std::string> checkWrapperLocalDestructorError(const clang::FunctionDecl& function,
                                                                       const clang::ASTContext& unitContext)
    {
        if (!unitContext.getLangOpts().CPlusPlus || !function.getBody())
        {
            return std::nullopt;
        }
        for (const auto* statement : function.getBody()->children())
        {
            if (const auto* declarations = llvm::dyn_cast<clang::DeclStmt>(statement))
            {
                for (const auto* item : declarations->decls())
                {
                    if (const auto* variable = llvm::dyn_cast<clang::VarDecl>(item);
                        variable && variable->hasLocalStorage() && variable->getType()->getAsCXXRecordDecl() &&
                        variable->getType()->getAsCXXRecordDecl()->hasDefinition() &&
                        !variable->getType()->getAsCXXRecordDecl()->hasTrivialDestructor())
                    {
                        clang::PrintingPolicy policy(unitContext.getLangOpts());
                        const std::string type = variable->getType().getUnqualifiedType().getAsString(policy);
                        return "the macro declares the local object '" + variable->getNameAsString() + "' of type '" +
                               type +
                               "', which C++ destroys at the end of the caller's scope; a NativeSharp call cannot "
                               "declare a local of its caller: declare it as `" +
                               type + " " + variable->getNameAsString() + " = new " + type + "(...);`";
                    }
                }
            }
        }
        return std::nullopt;
    }

    std::optional<CppTemplateInstantiation> expandCFunctionMacroCall(std::string_view name,
                                                                     std::span<const CppTemplateArgument> argumentTypes,
                                                                     const CppMacroCallSite* site = nullptr) const
    {
        CppMacroCallRequest request;
        request.name = std::string(name);
        request.arguments.assign(argumentTypes.begin(), argumentTypes.end());
        if (site)
        {
            request.site = *site;
        }
        auto batch = expandCFunctionMacroCallsBatchLocked(std::span<const CppMacroCallRequest>(&request, 1));
        return batch.empty() ? std::nullopt : std::move(batch.front());
    }

    std::vector<std::optional<CppTemplateInstantiation>>
    expandCFunctionMacroCallsBatchLocked(std::span<const CppMacroCallRequest> requests) const
    {
        std::vector<std::optional<CppTemplateInstantiation>> results(requests.size());
        if (!ast_ || requests.empty())
        {
            return results;
        }
        auto& preprocessor = ast_->getPreprocessor();
        const auto& sources = ast_->getSourceManager();
        auto& context = ast_->getASTContext();
        const bool cpp = context.getLangOpts().CPlusPlus;

        struct PendingItem
        {
            std::size_t requestIndex = 0;
            std::string name;
            std::string key;
            std::string wrapper;
            std::string parameterList;
            std::string unevaluated;
            std::string call;
            std::vector<bool> references;
            std::vector<std::pair<std::size_t, std::string>> valueSpellings;
            bool callSpecific = false;
            bool siteSensitive = false;
            bool volatileBuiltin = false;
            bool stringifiesValues = false;
            CppMacroCallSite site;
            std::vector<std::size_t> duplicateRequestIndices;
            std::vector<std::string> rejectedDiagnostics;
            bool finished = false;
        };

        const auto normalizeMacroSiteFile = [](std::string_view raw) -> std::string
        {
            if (raw.empty())
            {
                return {};
            }
            const auto norm = std::filesystem::path(std::u8string(raw.begin(), raw.end())).lexically_normal();
            const auto u8 = norm.generic_u8string();
            std::string out(reinterpret_cast<const char*>(u8.data()), u8.size());
#ifdef _WIN32
            for (char& ch : out)
                ch = static_cast<char>(std::tolower(static_cast<unsigned char>(ch)));
#endif
            return out;
        };
        const auto computeDeterministicMacroWrapper =
            [&](const std::string& macroName, const clang::MacroInfo& macroInfo, const std::string& canonicalKey,
                const std::string& paramList, const std::string& callText, const std::vector<bool>& refFlags,
                const std::vector<std::pair<std::size_t, std::string>>& spellings, bool includeSpellings,
                bool volatileMacro, std::size_t volatileSeq) -> std::string
        {
            std::vector<std::uint8_t> buf;
            buf.reserve(256 + canonicalKey.size() + paramList.size() + callText.size());
            const auto pushU64 = [&](std::uint64_t v)
            {
                for (unsigned i = 0; i < 8; ++i)
                {
                    buf.push_back(static_cast<std::uint8_t>((v >> (i * 8)) & 0xFFU));
                }
            };
            const auto pushStr = [&](std::string_view s)
            {
                pushU64(s.size());
                buf.insert(buf.end(), s.begin(), s.end());
            };
            pushStr("NativeSharp.CppMacroWrapperId");
            pushU64(cpp ? 1ULL : 0ULL);
            pushStr(options_.languageStandard);
            pushStr(options_.targetTriple);
            pushStr(options_.targetCpu);
            pushU64(static_cast<std::uint64_t>(options_.volatileMode));
            pushU64((options_.rtti ? 1ULL : 0ULL) | (options_.exceptions ? 2ULL : 0ULL));
            pushStr(macroName);
            pushU64(macroInfo.isVariadic() ? 1ULL : 0ULL);
            pushU64(macroInfo.getNumParams());
            for (const auto* param : macroInfo.params())
            {
                pushStr(param ? std::string_view(param->getName().data(), param->getName().size())
                              : std::string_view{});
            }
            pushU64(macroInfo.getNumTokens());
            for (const auto& tok : macroInfo.tokens())
            {
                pushStr(preprocessor.getSpelling(tok));
            }
            pushStr(canonicalKey);
            pushStr(paramList);
            pushStr(callText);
            pushU64(refFlags.size());
            for (const bool r : refFlags)
            {
                buf.push_back(r ? 1U : 0U);
            }
            if (includeSpellings)
            {
                pushU64(spellings.size());
                for (const auto& [idx, text] : spellings)
                {
                    pushU64(idx);
                    pushStr(text);
                }
            }
            if (volatileMacro)
            {
                pushU64(1ULL);
                pushU64(volatileSeq);
            }
            const std::string hex = basic::sha256Hex(basic::sha256(buf));
            return "__nsc_macro_" + macroName + "_" + hex.substr(0, 16);
        };

        std::vector<PendingItem> pending;
        std::unordered_map<std::string, std::size_t> pendingIndexByKey;
        std::size_t volatileSeqCounter = macroWrapperByCall_.size();

        for (std::size_t reqIndex = 0; reqIndex < requests.size(); ++reqIndex)
        {
            const auto& req = requests[reqIndex];
            const std::string_view name = req.name;
            const std::span<const CppTemplateArgument> argumentTypes = req.arguments;
            const CppMacroCallSite* site = (!req.site.file.empty() || req.site.line != 0) ? &req.site : nullptr;

            auto* identifier = preprocessor.getIdentifierInfo(name);
            const auto* info = identifier ? preprocessor.getMacroInfo(identifier) : nullptr;
            const bool functionAlias = info && !info->isFunctionLike() && macroAliasesFunction(*info);
            if (!info || (!info->isFunctionLike() && !functionAlias) || info->isBuiltinMacro())
            {
                continue;
            }
            const auto definition = info->getDefinitionLoc();
            if (definition.isInvalid() || sources.isWrittenInBuiltinFile(definition) ||
                sources.isWrittenInCommandLineFile(definition) || sources.isWrittenInScratchSpace(definition) ||
                name.starts_with("__nsc_"))
            {
                continue;
            }
            const auto aliasEnd = functionAlias ? macroAliasEnd(*info, preprocessor) : MacroAliasEnd{};
            const clang::MacroInfo* aliased = aliasEnd.macro;
            const clang::MacroInfo& expanded = aliased ? *aliased : *info;
            CppTemplateInstantiation result;
            const auto uses = macroParameterUses(expanded, preprocessor);
            const auto sensitivity = macroLocationSensitivity(*info, preprocessor);
            if (sensitivity.function)
            {
                result.diagnostics.push_back("the macro expansion uses the enclosing C function name, but a "
                                             "NativeSharp call is not inside one");
                results[reqIndex] = std::move(result);
                continue;
            }
            const bool siteSensitive = sensitivity.site;
            if (siteSensitive && (!site || site->line == 0 || site->file.empty()))
            {
                result.diagnostics.push_back(
                    "the macro expansion depends on the call site, but its location is unavailable");
                results[reqIndex] = std::move(result);
                continue;
            }
            if (expanded.isVariadic() && expanded.getNumParams() > 0 && uses.value.back() &&
                (uses.stringified.back() || uses.pasted.back()))
            {
                result.diagnostics.push_back("the macro turns its variable arguments into a string (#) or pastes them "
                                             "(##), and NativeSharp passes variable arguments only as values");
                results[reqIndex] = std::move(result);
                continue;
            }
            const std::size_t parameters = functionAlias && !aliased ? argumentTypes.size() : expanded.getNumParams();
            const bool variadic = expanded.isVariadic();
            if (variadic ? argumentTypes.size() + 1 < parameters : argumentTypes.size() != parameters)
            {
                result.diagnostics.push_back("the macro takes " +
                                             std::to_string(variadic ? parameters - 1 : parameters) +
                                             (variadic ? " or more" : "") + " arguments");
                results[reqIndex] = std::move(result);
                continue;
            }
            const bool bodyUsesSizeofOrTypeof = macroBodyUsesSizeofOrTypeof(expanded);
            std::string key(name);
            std::string declared;
            std::string unevaluated;
            std::string passed;
            std::vector<std::pair<std::size_t, std::string>> valueSpellings;
            const bool stringifiesValues = macroStringifiesValues_.contains(std::string(name));
            std::vector<bool> references;
            bool callSpecific = false;
            bool argFailed = false;
            for (std::size_t index = 0; index < argumentTypes.size(); ++index)
            {
                const auto& argument = argumentTypes[index];
                const std::size_t parameterIndex = variadic && index + 1 >= parameters ? parameters - 1 : index;
                const bool variadicPart = variadic && parameterIndex + 1 == parameters;
                const bool tokenArgument =
                    argument.token ||
                    (parameterIndex < uses.value.size() && !uses.value[parameterIndex] &&
                     (!variadicPart || uses.stringified.back() || uses.pasted.back() || uses.named.back()));
                if (tokenArgument)
                {
                    if (!argument.token || argument.sourceSpelling.empty())
                    {
                        result.diagnostics.push_back("argument " + std::to_string(index + 1) +
                                                     " is pasted or turned into a string and has no spelling");
                        argFailed = true;
                        break;
                    }
                    callSpecific = true;
                    const std::string tokenSpelling = !cpp && argument.sourceSpelling == "nullptr"
                                                          ? std::string("((void*)0)")
                                                          : argument.sourceSpelling;
                    key += (index ? ",#" : "(#") + tokenSpelling;
                    unevaluated += (unevaluated.empty() ? "" : ", ") + tokenSpelling;
                    passed += (passed.empty() ? "" : ", ") + tokenSpelling;
                    continue;
                }
                std::string spelling;
                if (argument.kind == CppTemplateArgument::Kind::Type && argument.recordUsr)
                {
                    const auto* tag = findTagByUsrLocked(*argument.recordUsr);
                    if (tag && cpp && !tag->getName().empty())
                    {
                        clang::PrintingPolicy policy(context.getLangOpts());
                        policy.SuppressTagKeyword = true;
                        policy.FullyQualifiedName = true;
                        // L-085: if a non-type declaration in the same scope hides the tag name
                        // (e.g. UCRT `int _stat64i32(...)` hiding `struct _stat64i32`), keep the
                        // elaborated tag keyword so C++ resolves the type unambiguously.
                        bool shadowedByNonType = false;
                        if (const auto* dc =
                                tag->getDeclContext() ? tag->getDeclContext()->getRedeclContext() : nullptr)
                        {
                            for (const auto* decl : dc->lookup(tag->getDeclName()))
                            {
                                if (!llvm::isa<clang::TypeDecl>(decl))
                                {
                                    shadowedByNonType = true;
                                    break;
                                }
                            }
                        }
                        spelling = (shadowedByNonType ? std::string(tag->getKindName()) + " ::" : std::string("::")) +
                                   clang::QualType(context.getCanonicalTagType(tag)).getAsString(policy);
                    }
                    else if (tag && !tag->getName().empty())
                    {
                        spelling = std::string(tag->getKindName()) + " " + tag->getNameAsString();
                    }
                    else if (tag && tag->getTypedefNameForAnonDecl())
                    {
                        spelling = cpp ? "::" + tag->getTypedefNameForAnonDecl()->getQualifiedNameAsString()
                                       : tag->getTypedefNameForAnonDecl()->getNameAsString();
                    }
                }
                else if (argument.kind == CppTemplateArgument::Kind::Type)
                {
                    const auto type = builtinTemplateArgumentType(context, argument.builtin);
                    if (!type.isNull() && !type->isVoidType())
                    {
                        spelling = type.getAsString();
                    }
                    else if (!type.isNull() && argument.pointerDepth > 0)
                    {
                        spelling = "void";
                    }
                    if (!cpp && spelling == "signed char" && !argument.cSignedChar)
                    {
                        spelling = "char";
                    }
                    if (cpp && argument.pointerDepth > 0 && spelling == "signed char" && !argument.cSignedChar)
                    {
                        spelling = "char";
                    }
                    if (!cpp && argument.pointerDepth == 0 && (spelling == "char" || spelling == "signed char"))
                    {
                        callSpecific = true;
                    }
                    // L-085: when a string literal (`const char*`) is passed to a direct function-alias macro
                    // whose target function takes `const wchar_t*` at this parameter (e.g. `_wstat` -> `_wstat64i32`),
                    // emit the wrapper parameter as `const wchar_t*` so NativeSharp converts the literal to UTF-16.
                    if (functionAlias && !aliased && aliasEnd.name && argument.builtin == "const char" &&
                        argument.pointerDepth == 1)
                    {
                        bool expectsWide = false;
                        bool expectsNarrow = false;
                        for (const clang::NamedDecl* decl :
                             context.getTranslationUnitDecl()->lookup(clang::DeclarationName(aliasEnd.name)))
                        {
                            const auto* fn = llvm::dyn_cast<clang::FunctionDecl>(decl);
                            if (!fn || index >= fn->getNumParams())
                            {
                                continue;
                            }
                            const auto paramTy =
                                fn->getParamDecl(static_cast<unsigned>(index))->getType().getCanonicalType();
                            if (!paramTy->isPointerType())
                            {
                                continue;
                            }
                            const auto pointee = paramTy->getPointeeType().getCanonicalType().getUnqualifiedType();
                            if (pointee->isWideCharType())
                            {
                                expectsWide = true;
                            }
                            else if (pointee->isCharType())
                            {
                                expectsNarrow = true;
                            }
                        }
                        if (expectsWide && !expectsNarrow)
                        {
                            spelling = "const wchar_t";
                        }
                    }
                }
                if (spelling.empty())
                {
                    result.diagnostics.push_back("argument " + std::to_string(index + 1) + " has no C type");
                    argFailed = true;
                    break;
                }
                if (argument.pointeeConst && argument.pointerDepth > 0 && !spelling.starts_with("const "))
                {
                    spelling = "const " + spelling;
                }
                // T06-03: only require callSpecific binding for pointer arguments when overload signatures collide
                // (const pointee, char/signed char pointer, or macro inspecting sizeof/typeof/#).
                if (argument.pointerDepth > 0 &&
                    (argument.pointeeConst || spelling.starts_with("const ") || spelling == "char" ||
                     spelling == "signed char" || bodyUsesSizeofOrTypeof))
                {
                    callSpecific = true;
                }
                spelling += std::string(argument.pointerDepth, '*');
                if (parameterIndex < uses.written.size() && uses.written[parameterIndex] && !argument.lvalue)
                {
                    result.diagnostics.push_back("the macro writes or takes the address of argument " +
                                                 std::to_string(index + 1) +
                                                 ", so it needs the caller's variable: pass it with ref ('ref " +
                                                 argument.sourceSpelling + "') instead of a copy");
                    argFailed = true;
                    break;
                }
                if (parameterIndex < uses.valueCount.size() && !argument.lvalue &&
                    (uses.valueCount[parameterIndex] > 1 || (uses.conditional && uses.valueCount[parameterIndex] > 0)))
                {
                    const auto& text = argument.sourceSpelling;
                    bool volatileName = false;
                    if (!text.empty() && std::all_of(text.begin(), text.end(),
                                                     [](char c)
                                                     {
                                                         return std::isalnum(static_cast<unsigned char>(c)) || c == '_';
                                                     }))
                    {
                        for (const auto* declaration : ast_->getASTContext().getTranslationUnitDecl()->decls())
                        {
                            if (const auto* variable = llvm::dyn_cast<clang::VarDecl>(declaration))
                            {
                                if (variable->getIdentifier() && variable->getName() == text &&
                                    (variable->getType().isVolatileQualified() || variable->getType()->isAtomicType()))
                                {
                                    volatileName = true;
                                }
                            }
                        }
                    }
                    if (!argument.sideEffectFree || volatileName)
                    {
                        result.diagnostics.push_back(
                            "the macro evaluates argument " + std::to_string(index + 1) + " " +
                            (uses.valueCount[parameterIndex] > 1 ? "more than once" : "conditionally") + ", and '" +
                            text +
                            "' may have side effects that NativeSharp would evaluate only once; "
                            "store the value in a local and pass the local");
                        argFailed = true;
                        break;
                    }
                }
                const std::string parameter = "__nsc_a" + std::to_string(index);
                key += (index ? "," : "(") + std::string(argument.lvalue ? "&" : "") + spelling;
                declared += (declared.empty() ? "" : ", ") + spelling + (argument.lvalue ? (cpp ? "& " : "* ") : " ") +
                            parameter;
                unevaluated += (unevaluated.empty() ? "" : ", ") + std::string("(*(") + spelling + "*)0)";
                const std::string value = argument.lvalue && !cpp ? "(*" + parameter + ")" : parameter;
                references.push_back(argument.lvalue);
                valueSpellings.emplace_back(index, argument.sourceSpelling);
                if (stringifiesValues)
                {
                    callSpecific = true;
                    key += "#" + argument.sourceSpelling;
                }
                passed += (passed.empty() ? "" : ", ") + value;
            }
            if (argFailed)
            {
                results[reqIndex] = std::move(result);
                continue;
            }
            key += ")";
            if (siteSensitive)
            {
                key += "@" + normalizeMacroSiteFile(site->file) + ":" + std::to_string(site->line);
                callSpecific = true;
            }
            const bool volatileMacro = sensitivity.volatileBuiltin;
            if (!volatileMacro)
            {
                if (const auto cached = macroWrapperByCall_.find(key); cached != macroWrapperByCall_.end())
                {
                    result.instantiated = true;
                    result.name = std::string(name);
                    if (callSpecific)
                    {
                        result.cMacroWrapper = cached->second;
                    }
                    results[reqIndex] = std::move(result);
                    continue;
                }
                if (const auto dup = pendingIndexByKey.find(key); dup != pendingIndexByKey.end())
                {
                    pending[dup->second].duplicateRequestIndices.push_back(reqIndex);
                    continue;
                }
            }
            PendingItem item;
            item.requestIndex = reqIndex;
            item.name = std::string(name);
            item.key = std::move(key);
            item.parameterList = declared.empty() ? "void" : declared;
            item.unevaluated = std::move(unevaluated);
            item.call = item.name + "(" + passed + ")";
            const bool anyParamStringified =
                stringifiesValues || std::any_of(uses.stringified.begin(), uses.stringified.end(),
                                                 [](bool v)
                                                 {
                                                     return v;
                                                 });
            item.wrapper = computeDeterministicMacroWrapper(item.name, expanded, item.key, item.parameterList,
                                                            item.call, references, valueSpellings, anyParamStringified,
                                                            volatileMacro, volatileMacro ? volatileSeqCounter++ : 0U);
            item.references = std::move(references);
            item.valueSpellings = std::move(valueSpellings);
            item.callSpecific = callSpecific;
            item.siteSensitive = siteSensitive;
            item.volatileBuiltin = volatileMacro;
            item.stringifiesValues = stringifiesValues;
            if (site)
            {
                item.site = *site;
            }
            if (!volatileMacro)
            {
                pendingIndexByKey.emplace(item.key, pending.size());
            }
            pending.push_back(std::move(item));
        }

        if (pending.empty())
        {
            return results;
        }

        const auto formatSiteWrapper = [](const std::string& baseForm, bool siteSensitive, const CppMacroCallSite& site)
        {
            if (!siteSensitive)
            {
                return baseForm;
            }
            std::string file;
            for (const char c : site.file)
            {
                if (c == '\\' || c == '"')
                {
                    file.push_back('\\');
                }
                file.push_back(c);
            }
            std::string oneLine = baseForm.starts_with('\n') ? baseForm.substr(1) : baseForm;
            std::replace(oneLine.begin(), oneLine.end(), '\n', ' ');
            return "\n#line " + std::to_string(site.line) + " \"" + file + "\"\n" + oneLine + "\n";
        };

        const auto publishItemResult = [&](const PendingItem& item, const CppTemplateInstantiation& value)
        {
            results[item.requestIndex] = value;
            for (const std::size_t dupIndex : item.duplicateRequestIndices)
            {
                results[dupIndex] = value;
            }
        };

        const auto handleStringifiedItem = [&](PendingItem& item, const std::string& snippet) -> bool
        {
            std::vector<std::pair<std::string, std::string>> spellings;
            for (const auto& [index, text] : item.valueSpellings)
            {
                if (text.empty())
                {
                    CppTemplateInstantiation err;
                    err.diagnostics.push_back("argument " + std::to_string(index + 1) +
                                              " is turned into a string and has no spelling");
                    publishItemResult(item, err);
                    item.finished = true;
                    return false;
                }
                const auto literal = cStringLiteral(text);
                spellings.emplace_back("\"__nsc_a" + std::to_string(index) + "\"", literal);
                spellings.emplace_back("\"(*__nsc_a" + std::to_string(index) + ")\"", literal);
            }
            std::string code = source_ + snippet;
            auto unit = expandStringifiedWrapper(code, item.wrapper, spellings);
            const bool failed = !unit || !unit->hasSema() || unit->getDiagnostics().hasErrorOccurred();
            if (failed)
            {
                return false;
            }
            const clang::FunctionDecl* fn = nullptr;
            for (const auto* declaration : unit->getASTContext().getTranslationUnitDecl()->decls())
            {
                if (const auto* candidate = llvm::dyn_cast<clang::FunctionDecl>(declaration);
                    candidate && candidate->getIdentifier() && candidate->getName() == item.wrapper)
                {
                    fn = candidate;
                    break;
                }
            }
            if (!fn || checkWrapperStringified(*fn))
            {
                CppTemplateInstantiation err;
                err.diagnostics.push_back("the macro turns an argument into a string (#), and a NativeSharp "
                                          "argument has no C/C++ spelling");
                publishItemResult(item, err);
                item.finished = true;
                return false;
            }
            if (!item.stringifiesValues)
            {
                macroStringifiesValues_.insert(item.name);
                item.callSpecific = true;
                for (const auto& [index, text] : item.valueSpellings)
                {
                    item.key += "#" + text;
                }
            }
            const std::string finalSnippet = code.size() > source_.size() ? code.substr(source_.size()) : snippet;
            if (registerAcceptedMacroWrapperLocked(*unit, *fn, item.key, item.wrapper, item.name, finalSnippet,
                                                   item.references))
            {
                CppTemplateInstantiation ok;
                ok.instantiated = true;
                ok.name = item.name;
                ok.nonCacheable = item.volatileBuiltin;
                if (item.callSpecific)
                {
                    ok.cMacroWrapper = item.wrapper;
                }
                publishItemResult(item, ok);
                item.finished = true;
                return true;
            }
            return false;
        };

        const auto runBatchPass = [&](std::span<const std::size_t> itemIndices,
                                      const std::function<std::string(const PendingItem&)>& formBuilder,
                                      bool detectCComparisonBool,
                                      std::vector<std::size_t>& needsBoolPromotion) -> std::vector<std::size_t>
        {
            std::vector<std::size_t> remaining;
            if (itemIndices.empty())
            {
                return remaining;
            }
            std::string batchCode = source_ + "\n";
            struct SlotMeta
            {
                std::size_t pendingIndex = 0;
                std::string snippet;
                std::string expectedFile;
                std::uint32_t expectedLineBegin = 0;
                std::uint32_t expectedLineEnd = 0;
            };
            std::vector<SlotMeta> slots;
            slots.reserve(itemIndices.size());
            std::uint32_t synthLine = 1000001;
            for (const std::size_t idx : itemIndices)
            {
                const auto& item = pending[idx];
                const std::string baseForm = formBuilder(item);
                const std::string snippet = formatSiteWrapper(baseForm, item.siteSensitive, item.site);
                SlotMeta slot;
                slot.pendingIndex = idx;
                slot.snippet = snippet;
                if (item.siteSensitive)
                {
                    slot.expectedFile = std::filesystem::path(item.site.file).filename().generic_string();
                    slot.expectedLineBegin = item.site.line;
                    slot.expectedLineEnd = item.site.line;
                    batchCode += snippet;
                    batchCode += "#line " + std::to_string(synthLine) + " \"__nsc_macro_batch__\"\n";
                }
                else
                {
                    const auto lineCount =
                        static_cast<std::uint32_t>(std::count(snippet.begin(), snippet.end(), '\n')) + 1;
                    slot.expectedFile = "__nsc_macro_batch__";
                    slot.expectedLineBegin = synthLine;
                    slot.expectedLineEnd = synthLine + lineCount;
                    batchCode += "#line " + std::to_string(synthLine) + " \"__nsc_macro_batch__\"\n";
                    batchCode += snippet;
                    batchCode += "\n";
                    synthLine += lineCount + 2;
                }
                slots.push_back(std::move(slot));
            }
            llvm::IntrusiveRefCntPtr<llvm::vfs::FileSystem> filesystem(llvm::vfs::createPhysicalFileSystem().release());
            if (filesystem->setCurrentWorkingDirectory(utf8(options_.workingDirectory)))
            {
                remaining.assign(itemIndices.begin(), itemIndices.end());
                return remaining;
            }
            macroWrapperDiagnostics_.clear();
            auto arguments = detail::buildClangInvocationArguments(options_);
            arguments.push_back("-ferror-limit=0");
            auto unit =
                detail::runClangSessionAction(batchCode, arguments, inputPath_, utf8(options_.driverReferencePath),
                                              &macroWrapperConsumer_, std::move(filesystem), CppCancellationToken{});
            if (!unit || !unit->hasSema())
            {
                remaining.assign(itemIndices.begin(), itemIndices.end());
                return remaining;
            }
            std::unordered_map<std::string_view, const clang::FunctionDecl*> declByWrapper;
            std::unordered_set<std::string_view> wantedNames;
            for (const auto& slot : slots)
            {
                wantedNames.insert(pending[slot.pendingIndex].wrapper);
            }
            for (const auto* declaration : unit->getASTContext().getTranslationUnitDecl()->decls())
            {
                const auto* fn = llvm::dyn_cast<clang::FunctionDecl>(declaration);
                if (!fn || !fn->getIdentifier())
                {
                    continue;
                }
                const auto rawName = fn->getName();
                const std::string_view fnName(rawName.data(), rawName.size());
                if (wantedNames.contains(fnName))
                {
                    declByWrapper.emplace(fnName, fn);
                }
            }
            std::vector<bool> slotHasError(slots.size(), false);
            std::vector<std::vector<std::string>> slotErrorTexts(slots.size());
            const auto matchLocationToSlot = [&](const CppSessionDiagnostic& diag) -> std::optional<std::size_t>
            {
                const auto checkLoc = [&](const std::optional<CppSourcePoint>& loc) -> std::optional<std::size_t>
                {
                    if (!loc)
                    {
                        return std::nullopt;
                    }
                    const std::string fname = loc->file.filename().generic_string();
                    for (std::size_t s = 0; s < slots.size(); ++s)
                    {
                        if (fname == slots[s].expectedFile && loc->line >= slots[s].expectedLineBegin &&
                            loc->line <= slots[s].expectedLineEnd)
                        {
                            return s;
                        }
                    }
                    return std::nullopt;
                };
                if (auto s = checkLoc(diag.location))
                {
                    return s;
                }
                for (const auto& note : diag.notes)
                {
                    if (auto s = checkLoc(note.location))
                    {
                        return s;
                    }
                }
                return std::nullopt;
            };
            for (const auto& diag : macroWrapperDiagnostics_)
            {
                if (diag.severity != CppSessionDiagnosticSeverity::Error &&
                    diag.severity != CppSessionDiagnosticSeverity::Fatal)
                {
                    continue;
                }
                if (const auto slotIdx = matchLocationToSlot(diag))
                {
                    slotHasError[*slotIdx] = true;
                    slotErrorTexts[*slotIdx].push_back(describeCppDiagnostic(diag));
                    for (const auto& note : diag.notes)
                    {
                        slotErrorTexts[*slotIdx].push_back(describeCppDiagnostic(note));
                    }
                }
            }
            for (std::size_t s = 0; s < slots.size(); ++s)
            {
                auto& item = pending[slots[s].pendingIndex];
                const auto fnIt = declByWrapper.find(item.wrapper);
                const clang::FunctionDecl* fn = fnIt != declByWrapper.end() ? fnIt->second : nullptr;
                const bool invalidFn = !fn || fn->isInvalidDecl() || !fn->hasBody() ||
                                       fn->getReturnType()->containsErrors() ||
                                       fn->getReturnType()->isUndeducedType() || slotHasError[s];
                if (invalidFn)
                {
                    if (item.rejectedDiagnostics.empty() && !slotErrorTexts[s].empty())
                    {
                        item.rejectedDiagnostics = std::move(slotErrorTexts[s]);
                    }
                    remaining.push_back(slots[s].pendingIndex);
                    continue;
                }
                if (auto dtorErr = checkWrapperLocalDestructorError(*fn, unit->getASTContext()))
                {
                    CppTemplateInstantiation err;
                    err.diagnostics.push_back(std::move(*dtorErr));
                    publishItemResult(item, err);
                    item.finished = true;
                    continue;
                }
                if (checkWrapperStringified(*fn))
                {
                    if (!handleStringifiedItem(item, slots[s].snippet) && !item.finished)
                    {
                        remaining.push_back(slots[s].pendingIndex);
                    }
                    continue;
                }
                if (detectCComparisonBool && !cpp && fn->getBody())
                {
                    bool isComparisonOrLogical = false;
                    for (const auto* stmt : fn->getBody()->children())
                    {
                        if (const auto* ret = llvm::dyn_cast<clang::ReturnStmt>(stmt); ret && ret->getRetValue())
                        {
                            const auto* value = ret->getRetValue()->IgnoreParenImpCasts();
                            const auto* binary = llvm::dyn_cast_or_null<clang::BinaryOperator>(value);
                            const auto* unary = llvm::dyn_cast_or_null<clang::UnaryOperator>(value);
                            if ((binary && (binary->isComparisonOp() || binary->isLogicalOp())) ||
                                (unary && unary->getOpcode() == clang::UO_LNot))
                            {
                                isComparisonOrLogical = true;
                            }
                        }
                    }
                    if (isComparisonOrLogical)
                    {
                        needsBoolPromotion.push_back(slots[s].pendingIndex);
                        continue;
                    }
                }
                if (registerAcceptedMacroWrapperLocked(*unit, *fn, item.key, item.wrapper, item.name, slots[s].snippet,
                                                       item.references))
                {
                    CppTemplateInstantiation ok;
                    ok.instantiated = true;
                    ok.name = item.name;
                    ok.nonCacheable = item.volatileBuiltin;
                    if (item.callSpecific)
                    {
                        ok.cMacroWrapper = item.wrapper;
                    }
                    publishItemResult(item, ok);
                    item.finished = true;
                }
                else
                {
                    remaining.push_back(slots[s].pendingIndex);
                }
            }
            return remaining;
        };

        std::vector<std::size_t> activeIndices;
        activeIndices.reserve(pending.size());
        for (std::size_t i = 0; i < pending.size(); ++i)
        {
            activeIndices.push_back(i);
        }
        std::vector<std::size_t> unusedBoolPromotion;

        if (cpp)
        {
            activeIndices = runBatchPass(
                activeIndices,
                [](const PendingItem& item)
                {
                    return "\ninline auto " + item.wrapper + "(" + item.parameterList + ")\n{ return " + item.call +
                           "; }\n";
                },
                false, unusedBoolPromotion);
            if (!activeIndices.empty())
            {
                activeIndices = runBatchPass(
                    activeIndices,
                    [](const PendingItem& item)
                    {
                        return "\ninline void " + item.wrapper + "(" + item.parameterList + ")\n{ " + item.call +
                               "; }\n";
                    },
                    false, unusedBoolPromotion);
            }
        }
        else
        {
            std::vector<std::size_t> boolItems;
            activeIndices = runBatchPass(
                activeIndices,
                [](const PendingItem& item)
                {
                    return "\nstatic inline __typeof__(" + item.name + "(" + item.unevaluated + ")) " + item.wrapper +
                           "(" + item.parameterList + ")\n{ return " + item.call + "; }\n";
                },
                true, boolItems);
            if (!boolItems.empty())
            {
                auto boolFailed = runBatchPass(
                    boolItems,
                    [](const PendingItem& item)
                    {
                        return "\nstatic inline _Bool " + item.wrapper + "(" + item.parameterList + ")\n{ return " +
                               item.call + "; }\n";
                    },
                    false, unusedBoolPromotion);
                activeIndices.insert(activeIndices.end(), boolFailed.begin(), boolFailed.end());
            }
            if (!activeIndices.empty())
            {
                activeIndices = runBatchPass(
                    activeIndices,
                    [](const PendingItem& item)
                    {
                        return "\nstatic inline __typeof__((0, " + item.name + "(" + item.unevaluated + "))) " +
                               item.wrapper + "(" + item.parameterList + ")\n{ return " + item.call + "; }\n";
                    },
                    false, unusedBoolPromotion);
            }
            if (!activeIndices.empty())
            {
                std::vector<std::size_t> probedIndices;
                std::unordered_map<std::size_t, std::string> probedTypes;
                std::vector<std::size_t> unprobedIndices;
                for (const std::size_t idx : activeIndices)
                {
                    const auto& item = pending[idx];
                    const std::string probeName = "__nsc_type_probe_" + item.wrapper;
                    std::string probe = source_ + "\nstatic inline void " + probeName + "(" + item.parameterList +
                                        ")\n{ __typeof__(" + item.call + ") __nsc_result = " + item.call +
                                        "; (void)__nsc_result; }\n";
                    llvm::IntrusiveRefCntPtr<llvm::vfs::FileSystem> probeFilesystem(
                        llvm::vfs::createPhysicalFileSystem().release());
                    std::string deducedType;
                    if (!probeFilesystem->setCurrentWorkingDirectory(utf8(options_.workingDirectory)))
                    {
                        std::vector<CppSessionDiagnostic> probeDiagnostics;
                        detail::DiagnosticCollector probeCollector(probeDiagnostics);
                        auto probeUnit = detail::runClangSessionAction(
                            probe, detail::buildClangInvocationArguments(options_), inputPath_,
                            utf8(options_.driverReferencePath), &probeCollector, std::move(probeFilesystem),
                            CppCancellationToken{});
                        if (probeUnit && !probeUnit->getDiagnostics().hasErrorOccurred())
                        {
                            for (const auto* declaration : probeUnit->getASTContext().getTranslationUnitDecl()->decls())
                            {
                                if (const auto* fn = llvm::dyn_cast<clang::FunctionDecl>(declaration);
                                    fn && fn->getIdentifier() && fn->getName() == probeName && fn->getBody())
                                {
                                    for (const auto* stmt : fn->getBody()->children())
                                    {
                                        if (const auto* decls = llvm::dyn_cast<clang::DeclStmt>(stmt))
                                        {
                                            for (const auto* d : decls->decls())
                                            {
                                                if (const auto* var = llvm::dyn_cast<clang::VarDecl>(d);
                                                    var && var->getName() == "__nsc_result")
                                                {
                                                    const auto type =
                                                        var->getType().getCanonicalType().getUnqualifiedType();
                                                    if (!type->isVoidType() && !type->isArrayType() &&
                                                        !type->isFunctionType() &&
                                                        (type->isScalarType() ||
                                                         (type->isRecordType() &&
                                                          !type->getAsRecordDecl()->getDeclName().isEmpty())))
                                                    {
                                                        clang::PrintingPolicy policy(
                                                            probeUnit->getASTContext().getLangOpts());
                                                        deducedType = type.getAsString(policy);
                                                    }
                                                }
                                            }
                                        }
                                    }
                                }
                            }
                        }
                    }
                    if (!deducedType.empty())
                    {
                        probedTypes.emplace(idx, std::move(deducedType));
                        probedIndices.push_back(idx);
                    }
                    else
                    {
                        unprobedIndices.push_back(idx);
                    }
                }
                if (!probedIndices.empty())
                {
                    auto probedFailed = runBatchPass(
                        probedIndices,
                        [&](const PendingItem& item)
                        {
                            const auto& ty = probedTypes.at(static_cast<std::size_t>(&item - pending.data()));
                            return "\nstatic inline " + ty + " " + item.wrapper + "(" + item.parameterList +
                                   ")\n{ return " + item.call + "; }\n";
                        },
                        false, unusedBoolPromotion);
                    unprobedIndices.insert(unprobedIndices.end(), probedFailed.begin(), probedFailed.end());
                }
                activeIndices = std::move(unprobedIndices);
            }
            if (!activeIndices.empty())
            {
                activeIndices = runBatchPass(
                    activeIndices,
                    [](const PendingItem& item)
                    {
                        return "\nstatic inline void " + item.wrapper + "(" + item.parameterList + ")\n{ " + item.call +
                               "; }\n";
                    },
                    false, unusedBoolPromotion);
            }
        }

        for (const std::size_t idx : activeIndices)
        {
            const auto& item = pending[idx];
            if (item.finished)
            {
                continue;
            }
            CppTemplateInstantiation err;
            err.diagnostics.push_back("Clang cannot expand the macro with these argument types");
            err.diagnostics.insert(err.diagnostics.end(), item.rejectedDiagnostics.begin(),
                                   item.rejectedDiagnostics.end());
            publishItemResult(item, err);
        }
        return results;
    }

    // T19-040: the macros whose expansion stringifies a value argument. / Las macros cuya expansion convierte en
    //     cadena un argumento valor.
    mutable std::set<std::string> macroStringifiesValues_;

    // EN: T19-040. Preprocesses `code`, whose last function is `wrapper`, and analyzes `source_` with that
    //     function as Clang expanded it, each placeholder string replaced by the text of the call. Updates `code`
    //     to the new source; null when Clang rejects it.
    // ES: T19-040. Preprocesa `code`, cuya ultima funcion es `wrapper`, y analiza `source_` con esa funcion tal como
    //     la expandio Clang, cada cadena provisional sustituida por el texto de la llamada. Actualiza `code` con la
    //     fuente nueva; nulo si Clang la rechaza.
    std::unique_ptr<clang::ASTUnit>
    expandStringifiedWrapper(std::string& code, const std::string& wrapper,
                             const std::vector<std::pair<std::string, std::string>>& spellings) const
    {
        llvm::IntrusiveRefCntPtr<llvm::vfs::FileSystem> filesystem(llvm::vfs::createPhysicalFileSystem().release());
        if (filesystem->setCurrentWorkingDirectory(utf8(options_.workingDirectory)))
        {
            return nullptr;
        }
        macroWrapperDiagnostics_.clear();
        const auto preprocessed = detail::preprocessClangSessionSource(
            code, detail::buildClangInvocationArguments(options_), inputPath_, utf8(options_.driverReferencePath),
            std::move(filesystem), &macroWrapperDiagnostics_);
        if (!preprocessed)
        {
            return nullptr;
        }
        const auto at = preprocessed->rfind(wrapper);
        if (at == std::string::npos)
        {
            return nullptr;
        }
        const auto start = preprocessed->rfind('\n', at);
        std::string function;
        std::size_t line = start == std::string::npos ? 0 : start + 1;
        while (line < preprocessed->size())
        {
            const auto end = preprocessed->find('\n', line);
            const auto text = preprocessed->substr(line, end == std::string::npos ? std::string::npos : end - line);
            if (!text.starts_with("#"))
            {
                function += text + "\n";
            }
            if (end == std::string::npos)
            {
                break;
            }
            line = end + 1;
        }
        for (const auto& [placeholder, literal] : spellings)
        {
            for (auto found = function.find(placeholder); found != std::string::npos;
                 found = function.find(placeholder, found + literal.size()))
            {
                function.replace(found, placeholder.size(), literal);
            }
        }
        code = source_ + "\n" + function;
        llvm::IntrusiveRefCntPtr<llvm::vfs::FileSystem> again(llvm::vfs::createPhysicalFileSystem().release());
        if (again->setCurrentWorkingDirectory(utf8(options_.workingDirectory)))
        {
            return nullptr;
        }
        macroWrapperDiagnostics_.clear();
        return detail::runClangSessionAction(code, detail::buildClangInvocationArguments(options_), inputPath_,
                                             utf8(options_.driverReferencePath), &macroWrapperConsumer_,
                                             std::move(again), CppCancellationToken{});
    }

    // EN: NA3. A record that another session of the project declares, named by its qualified C++ name: declared here
    //     (incomplete) in its namespaces, once, for a pointer template argument; its identity (namespaces and name in
    //     the project's module) is the one the other session gives it. A nested or templated name is not declared.
    // ES: NA3. Un record que declara otra sesion del proyecto, por su nombre C++ calificado: se declara aqui
    //     (incompleto) en sus namespaces, una vez, para un argumento de plantilla puntero; su identidad es la que le da
    //     la otra sesion. Un nombre anidado o de plantilla no se declara.
    const clang::TagDecl* declareForeignRecord(const std::string& qualifiedName) const
    {
        if (qualifiedName.empty() || qualifiedName.find('<') != std::string::npos)
        {
            return nullptr;
        }
        auto& context = ast_->getASTContext();
        std::vector<std::string> path;
        for (std::size_t start = 0;;)
        {
            const auto end = qualifiedName.find("::", start);
            path.push_back(qualifiedName.substr(start, end == std::string::npos ? std::string::npos : end - start));
            if (end == std::string::npos)
            {
                break;
            }
            start = end + 2;
        }
        const std::string name = path.back();
        path.pop_back();
        const auto& sources = context.getSourceManager();
        const auto location = sources.getLocForEndOfFile(sources.getMainFileID());
        clang::DeclContext* scope = context.getTranslationUnitDecl();
        for (const auto& segment : path)
        {
            if (segment.empty())
            {
                return nullptr;
            }
            auto* identifier = &context.Idents.get(segment);
            clang::NamespaceDecl* existing = nullptr;
            for (auto* declaration : scope->decls())
            {
                if (auto* ns = llvm::dyn_cast<clang::NamespaceDecl>(declaration);
                    ns && ns->getIdentifier() == identifier)
                {
                    existing = ns;
                    break;
                }
                // A record of that name: the name is nested in a record. / Anidado en un record.
                if (auto* named = llvm::dyn_cast<clang::NamedDecl>(declaration);
                    named && named->getIdentifier() == identifier && !llvm::isa<clang::NamespaceDecl>(declaration))
                {
                    return nullptr;
                }
            }
            if (!existing)
            {
                existing =
                    clang::NamespaceDecl::Create(context, scope, false, location, location, identifier, nullptr, false);
                scope->addDecl(existing);
            }
            scope = existing;
        }
        auto* identifier = &context.Idents.get(name);
        for (auto* declaration : scope->decls())
        {
            if (auto* tag = llvm::dyn_cast<clang::TagDecl>(declaration); tag && tag->getIdentifier() == identifier)
            {
                return tag;
            }
        }
        auto* record =
            clang::CXXRecordDecl::Create(context, clang::TagTypeKind::Class, scope, location, location, identifier);
        scope->addDecl(record);
        invalidateAstCachesLocked(false);
        return record;
    }

    // EN: T13-007. The C++ struct that mirrors a NativeSharp struct: declared once per session, in
    //     `__nsc::<module>::<namespace>`, with the fields of the struct in order; Clang lays it out.
    // ES: T13-007. El struct C++ espejo de un struct NativeSharp: se declara una vez por sesion, en
    //     `__nsc::<modulo>::<namespace>`, con los campos del struct en orden; Clang calcula su layout.
    // EN: MM1. The C++ source of the NativeSharp struct mirrors, in the order they were completed: the member
    //     adapters are compiled by reparsing the source, where the mirrors built in the AST do not exist, so an
    //     adapter that names one (`quickSort<SortPred>` of `b3AlignedObjectArray<SortInst>`) needs them as text.
    // ES: MM1. La fuente C++ de los espejos de structs NativeSharp, en el orden en que se completaron: los
    //     adaptadores de miembro se compilan reanalizando la fuente, donde no existen los espejos construidos en el
    //     AST, asi que un adaptador que nombra uno los necesita como texto.
    std::string nativeStructMirrorSource() const
    {
        if (!ast_ || (nativeStructMirrorOrder_.empty() && nativeEnumMirrorOrder_.empty()))
        {
            return {};
        }
        auto& context = ast_->getASTContext();
        clang::PrintingPolicy policy(context.getLangOpts());
        policy.FullyQualifiedName = true;
        policy.SuppressScope = false;
        std::string text;
        llvm::raw_string_ostream out(text);
        // L-101: the enum mirrors first, since a struct mirror field can name one. / Primero los espejos de enums.
        for (const auto* enumeration : nativeEnumMirrorOrder_)
        {
            std::vector<std::string> namespaces;
            for (const auto* scope = enumeration->getDeclContext(); scope && !scope->isTranslationUnit();
                 scope = scope->getParent())
            {
                if (const auto* ns = llvm::dyn_cast<clang::NamespaceDecl>(scope))
                {
                    namespaces.insert(namespaces.begin(), ns->getNameAsString());
                }
            }
            for (const auto& name : namespaces)
            {
                out << "namespace " << name << " { ";
            }
            out << "enum class " << enumeration->getName() << " : ";
            enumeration->getIntegerType().getCanonicalType().print(out, policy);
            out << " {};";
            for (std::size_t index = 0; index < namespaces.size(); ++index)
            {
                out << " }";
            }
            out << "\n";
        }
        for (const auto* record : nativeStructMirrorOrder_)
        {
            std::vector<std::string> namespaces;
            for (const auto* scope = record->getDeclContext(); scope && !scope->isTranslationUnit();
                 scope = scope->getParent())
            {
                if (const auto* ns = llvm::dyn_cast<clang::NamespaceDecl>(scope))
                {
                    namespaces.insert(namespaces.begin(), ns->getNameAsString());
                }
            }
            for (const auto& name : namespaces)
            {
                out << "namespace " << name << " { ";
            }
            out << "struct ";
            if (const unsigned alignment = record->getMaxAlignment(); alignment != 0)
            {
                out << "alignas(" << alignment / context.getCharWidth() << ") ";
            }
            out << record->getName();
            // L-106: the C++ record base. / La base record C++.
            if (record->isCompleteDefinition() && record->getNumBases() != 0)
            {
                out << " : public ";
                record->bases_begin()->getType().getCanonicalType().print(out, policy);
            }
            if (record->isCompleteDefinition())
            {
                out << " {\n";
                for (const auto* member : record->decls())
                {
                    if (const auto* field = llvm::dyn_cast<clang::FieldDecl>(member))
                    {
                        field->getType().getCanonicalType().print(out, policy, field->getName());
                        out << ";\n";
                    }
                    else if (const auto* destructor = llvm::dyn_cast<clang::CXXDestructorDecl>(member);
                             destructor && !destructor->isImplicit())
                    {
                        out << "~" << record->getName() << "() noexcept;\n"; // L-105
                    }
                    else if (const auto* method = llvm::dyn_cast<clang::CXXMethodDecl>(member);
                             method && !method->isImplicit())
                    {
                        const auto* prototype = method->getType()->castAs<clang::FunctionProtoType>();
                        prototype->getReturnType().getCanonicalType().print(out, policy);
                        out << " " << method->getNameAsString() << "(";
                        for (unsigned index = 0; index < prototype->getNumParams(); ++index)
                        {
                            if (index)
                            {
                                out << ", ";
                            }
                            prototype->getParamType(index).getCanonicalType().print(out, policy);
                        }
                        out << ")" << (method->isConst() ? " const" : "") << ";\n";
                    }
                }
                out << "}";
            }
            out << ";";
            for (std::size_t index = 0; index < namespaces.size(); ++index)
            {
                out << " }";
            }
            out << "\n";
        }
        // EN: L-096. `std::unique_ptr<NsClass>` deletes through `std::default_delete<ClassMirror>`; the mirror is
        //     incomplete, so each class mirror specializes it to destroy the object with the NativeSharp runtime.
        // ES: L-096. `std::unique_ptr<NsClass>` borra mediante `std::default_delete<EspejoClase>`; el espejo es
        //     incompleto, asi que cada espejo de clase lo especializa para destruir el objeto con el runtime.
        if (!nativeClassMirrors_.empty())
        {
            out << "#include <memory>\n";
            out << "extern \"C\" void __nsc_destroy_class_object(void* __p) noexcept;\n";
            clang::PrintingPolicy classPolicy(context.getLangOpts());
            classPolicy.SuppressTagKeyword = true;
            classPolicy.FullyQualifiedName = true;
            for (const auto* record : nativeClassMirrors_)
            {
                const std::string spelling =
                    clang::QualType(context.getCanonicalTagType(record)).getAsString(classPolicy);
                out << "template<> struct std::default_delete<::" << spelling << "> {\n"
                    << "constexpr default_delete() noexcept = default;\n"
                    << "void operator()(::" << spelling
                    << "* __p) const noexcept { __nsc_destroy_class_object(__p); }\n"
                    << "};\n";
            }
        }
        if (!makeSharedClassHelperDefs_.empty())
        {
            out << "extern \"C\" void __nsc_destroy_class_object(void* __p) noexcept;\n";
            out << "namespace __nsc_rt {\n";
            out << "struct __class_deleter { void operator()(void* __p) const noexcept "
                   "{ __nsc_destroy_class_object(__p); } };\n";
            for (const auto& def : makeSharedClassHelperDefs_)
            {
                out << def;
            }
            out << "}\n";
        }
        return text;
    }

    clang::QualType nativeStructMirror(const CppNativeStruct& structure, unsigned depth = 0) const
    {
        auto& context = ast_->getASTContext();
        if (depth > 16 || structure.name.empty() || structure.moduleName.empty())
        {
            return {};
        }
        std::string key(cppNativeStructNamespace);
        key += "::" + structure.moduleName;
        for (const auto& segment : structure.namespaceSegments)
        {
            key += "::" + segment;
        }
        for (const auto& segment : structure.containingTypes)
        {
            key += "::" + segment; // NT1
        }
        key += "::" + structure.name;
        if (const auto found = nativeStructMirrors_.find(key); found != nativeStructMirrors_.end())
        {
            return context.getCanonicalTagType(found->second);
        }
        if (const auto found = nativeEnumMirrors_.find(key); found != nativeEnumMirrors_.end())
        {
            return context.getCanonicalTagType(found->second);
        }
        // EN: L-101. A NativeSharp enum: a complete scoped enum with its fixed underlying type and no enumerators,
        //     declared in the namespaces a struct mirror uses.
        // ES: L-101. Un enum NativeSharp: un enum con ambito completo, con su tipo subyacente fijo y sin
        //     enumeradores, en los namespaces que usa un espejo de struct.
        if (structure.isEnum)
        {
            const auto underlying = builtinTemplateArgumentType(context, structure.enumUnderlying);
            if (underlying.isNull() || !underlying->isIntegerType())
            {
                return {};
            }
            const auto valid = [](std::string_view text)
            {
                if (text.empty() || !(std::isalpha(static_cast<unsigned char>(text.front())) || text.front() == '_'))
                {
                    return false;
                }
                for (const char c : text)
                {
                    if (!std::isalnum(static_cast<unsigned char>(c)) && c != '_')
                    {
                        return false;
                    }
                }
                return true;
            };
            if (!valid(structure.name))
            {
                return {};
            }
            const auto& sources = context.getSourceManager();
            const auto location = sources.getLocForEndOfFile(sources.getMainFileID());
            clang::DeclContext* scope = context.getTranslationUnitDecl();
            std::vector<std::string> path{std::string(cppNativeStructNamespace), structure.moduleName};
            path.insert(path.end(), structure.namespaceSegments.begin(), structure.namespaceSegments.end());
            for (const auto& type : structure.containingTypes)
            {
                path.push_back(cppNativeContainingTypeNamespace(type)); // L-104
            }
            for (const auto& segment : path)
            {
                if (!valid(segment))
                {
                    return {};
                }
                auto* name = &context.Idents.get(segment);
                clang::NamespaceDecl* existing = nullptr;
                for (auto* declaration : scope->decls())
                {
                    if (auto* ns = llvm::dyn_cast<clang::NamespaceDecl>(declaration); ns && ns->getIdentifier() == name)
                    {
                        existing = ns;
                        break;
                    }
                }
                if (!existing)
                {
                    existing =
                        clang::NamespaceDecl::Create(context, scope, false, location, location, name, nullptr, false);
                    scope->addDecl(existing);
                }
                scope = existing;
            }
            auto* enumeration = clang::EnumDecl::Create(context, scope, location, location,
                                                        &context.Idents.get(structure.name), nullptr, true, true, true);
            enumeration->setIntegerType(underlying);
            enumeration->setPromotionType(
                context.isPromotableIntegerType(underlying) ? context.getPromotedIntegerType(underlying) : underlying);
            enumeration->completeDefinition(underlying, enumeration->getPromotionType(),
                                            context.getIntWidth(underlying), 0);
            enumeration->setAccess(clang::AS_none);
            scope->addDecl(enumeration);
            nativeEnumMirrors_.emplace(key, enumeration);
            nativeEnumMirrorOrder_.push_back(enumeration);
            invalidateAstCachesLocked(false);
            return context.getCanonicalTagType(enumeration);
        }
        // NA2: an opaque mirror is only declared. / Un espejo opaco solo se declara.
        const bool opaque = structure.opaque;
        const auto identifier = [&](std::string_view text) -> clang::IdentifierInfo*
        {
            if (text.empty() || !(std::isalpha(static_cast<unsigned char>(text.front())) || text.front() == '_'))
            {
                return nullptr;
            }
            for (const char c : text)
            {
                if (!std::isalnum(static_cast<unsigned char>(c)) && c != '_')
                {
                    return nullptr;
                }
            }
            return &context.Idents.get(text);
        };
        std::vector<std::pair<clang::QualType, clang::IdentifierInfo*>> fields;
        for (const auto& field : opaque ? std::vector<CppNativeStructField>{} : structure.fields)
        {
            clang::QualType type;
            if (field.structure)
            {
                type = nativeStructMirror(*field.structure, depth + 1);
            }
            else if (field.recordUsr) // NA1: an imported C++ record. / Un record C++ importado.
            {
                if (const auto* tag = findTagByUsrLocked(*field.recordUsr))
                {
                    type = context.getCanonicalTagType(tag);
                }
            }
            else
            {
                type = builtinTemplateArgumentType(context, field.builtin);
            }
            auto* name = identifier(field.name);
            if (type.isNull() || !name || (type->isVoidType() && field.pointerDepth == 0))
            {
                return {};
            }
            if (field.pointeeConst && field.pointerDepth > 0)
            {
                type.addConst(); // MM2
            }
            for (unsigned level = 0; level < field.pointerDepth; ++level)
            {
                type = context.getPointerType(type);
            }
            // NA1: a fixed array field, built from the innermost extent. / Un campo arreglo fijo, desde la extension
            //     interior.
            for (auto extent = field.arrayExtents.rbegin(); extent != field.arrayExtents.rend(); ++extent)
            {
                type = context.getConstantArrayType(type, llvm::APInt(64, *extent), nullptr,
                                                    clang::ArraySizeModifier::Normal, 0);
            }
            fields.emplace_back(type, name);
        }
        auto* recordName = identifier(structure.name);
        // L-106: the C++ record base, which must be complete. / La base record C++, que debe estar completa.
        const clang::CXXRecordDecl* baseRecord = nullptr;
        if (!opaque && structure.baseRecordUsr)
        {
            const auto* tag = findTagByUsrLocked(*structure.baseRecordUsr);
            const auto* candidate = tag ? llvm::dyn_cast<clang::CXXRecordDecl>(tag) : nullptr;
            baseRecord = candidate ? candidate->getDefinition() : nullptr;
            if (!baseRecord)
            {
                return {};
            }
        }
        // MM1: a struct with no fields but methods (a functor) is an empty C++ struct. / Un struct sin campos pero con
        //     metodos (un functor) es un struct C++ vacio.
        if (!recordName ||
            (fields.empty() && !opaque && structure.methods.empty() && !baseRecord && !structure.hasDestructor))
        {
            return {};
        }
        const auto& sources = context.getSourceManager();
        const auto location = sources.getLocForEndOfFile(sources.getMainFileID());
        clang::DeclContext* scope = context.getTranslationUnitDecl();
        std::vector<std::string> path{std::string(cppNativeStructNamespace), structure.moduleName};
        path.insert(path.end(), structure.namespaceSegments.begin(), structure.namespaceSegments.end());
        // NT1: a nested NativeSharp struct is mirrored in namespaces named after its containing types.
        // L-104: `<Type>__nsc_t`, distinct from the mirror of the containing type. / Distinto del espejo del
        // contenedor.
        for (const auto& type : structure.containingTypes)
        {
            path.push_back(cppNativeContainingTypeNamespace(type));
        }
        for (const auto& segment : path)
        {
            auto* name = identifier(segment);
            if (!name)
            {
                return {};
            }
            clang::NamespaceDecl* existing = nullptr;
            for (auto* declaration : scope->decls())
            {
                if (auto* ns = llvm::dyn_cast<clang::NamespaceDecl>(declaration); ns && ns->getIdentifier() == name)
                {
                    existing = ns;
                    break;
                }
            }
            if (!existing)
            {
                existing =
                    clang::NamespaceDecl::Create(context, scope, false, location, location, name, nullptr, false);
                scope->addDecl(existing);
            }
            scope = existing;
        }
        auto* record =
            clang::CXXRecordDecl::Create(context, clang::TagTypeKind::Struct, scope, location, location, recordName);
        if (opaque)
        {
            scope->addDecl(record);
            nativeStructMirrors_.emplace(key, record);
            nativeStructMirrorOrder_.push_back(record); // MM1
            if (structure.isClass)
            {
                nativeClassMirrors_.push_back(record);   // L-096
                declareClassMirrorDeleterLocked(record); // L-111
            }
            return context.getCanonicalTagType(record);
        }
        record->startDefinition();
        // L-106: `struct Mirror : public Base`. / El espejo deriva publicamente de la base.
        if (baseRecord)
        {
            const auto baseType = context.getCanonicalTagType(baseRecord);
            auto* specifier = new (context)
                clang::CXXBaseSpecifier(clang::SourceRange(location, location), false, false, clang::AS_public,
                                        context.getTrivialTypeSourceInfo(baseType, location), clang::SourceLocation());
            const clang::CXXBaseSpecifier* const bases[] = {specifier};
            record->setBases(bases, 1);
        }
        for (const auto& [type, name] : fields)
        {
            auto* field = clang::FieldDecl::Create(context, record, location, location, name, type,
                                                   context.getTrivialTypeSourceInfo(type, location), nullptr, false,
                                                   clang::ICIS_NoInit);
            field->setAccess(clang::AS_public);
            record->addDecl(field);
        }
        // NA1: the struct's `align(N)`. / El `align(N)` del struct.
        if (structure.alignmentBytes != 0)
        {
            record->addAttr(clang::AlignedAttr::CreateImplicit(
                context, true,
                clang::IntegerLiteral::Create(context, llvm::APInt(32, structure.alignmentBytes), context.IntTy,
                                              location),
                clang::SourceRange(location, location), clang::AlignedAttr::GNU_aligned));
        }
        // EN: MM1. The public instance methods of the struct, declared without a body: a C++ template that calls one
        //     (`CompareFunc(a, b)`, `key.getHash()`) references its mangled name, which NativeSharp defines. A method
        //     whose signature has no C++ spelling here is not declared.
        // ES: MM1. Los metodos de instancia publicos del struct, declarados sin cuerpo: una plantilla C++ que llama
        //     uno referencia su nombre decorado, que NativeSharp define. Un metodo cuya firma no tiene escritura C++
        //     aqui no se declara.
        std::vector<std::pair<const CppNativeStructMethod*, clang::CXXMethodDecl*>> declaredMethods;
        for (const auto& method : structure.methods)
        {
            const auto parameterType = [&](const CppNativeStructParameter& parameter) -> clang::QualType
            {
                clang::QualType type;
                if (parameter.structure)
                {
                    type = parameter.structure.get() == &structure || parameter.structure->name == structure.name
                               ? context.getCanonicalTagType(record)
                               : nativeStructMirror(*parameter.structure, depth + 1);
                }
                else if (parameter.recordUsr)
                {
                    if (const auto* tag = findTagByUsrLocked(*parameter.recordUsr))
                    {
                        type = context.getCanonicalTagType(tag);
                    }
                }
                else
                {
                    type = builtinTemplateArgumentType(context, parameter.builtin);
                }
                if (type.isNull())
                {
                    return {};
                }
                if (parameter.pointeeConst && parameter.pointerDepth > 0)
                {
                    type.addConst(); // MM2
                }
                for (unsigned level = 0; level < parameter.pointerDepth; ++level)
                {
                    type = context.getPointerType(type);
                }
                if (parameter.reference)
                {
                    if (parameter.constReference)
                    {
                        type.addConst();
                    }
                    type = context.getLValueReferenceType(type);
                }
                return type;
            };
            // MM2: a result that is not a builtin scalar is spelled as a parameter. / Se escribe como un parametro.
            const auto result = method.result ? parameterType(*method.result)
                                : method.returnBuiltin.empty()
                                    ? context.VoidTy
                                    : builtinTemplateArgumentType(context, method.returnBuiltin);
            if (result.isNull())
            {
                continue;
            }
            std::vector<clang::QualType> parameterTypes;
            bool spellable = true;
            for (const auto& parameter : method.parameters)
            {
                auto type = parameterType(parameter);
                if (type.isNull())
                {
                    spellable = false;
                    break;
                }
                parameterTypes.push_back(type);
            }
            clang::DeclarationName declarationName;
            if (method.name == "op_Call")
            {
                declarationName = context.DeclarationNames.getCXXOperatorName(clang::OO_Call);
            }
            else if (auto* methodName = identifier(method.name))
            {
                declarationName = methodName;
            }
            if (!spellable || declarationName.isEmpty())
            {
                continue;
            }
            clang::FunctionProtoType::ExtProtoInfo prototype;
            if (method.isConst)
            {
                prototype.TypeQuals.addConst();
            }
            const auto functionType = context.getFunctionType(result, parameterTypes, prototype);
            auto* declaration = clang::CXXMethodDecl::Create(
                context, record, location, clang::DeclarationNameInfo(declarationName, location), functionType,
                context.getTrivialTypeSourceInfo(functionType, location), clang::SC_None, false, false,
                clang::ConstexprSpecKind::Unspecified, location);
            declaration->setAccess(clang::AS_public);
            std::vector<clang::ParmVarDecl*> parameters;
            for (const auto& type : parameterTypes)
            {
                auto* parameter = clang::ParmVarDecl::Create(context, declaration, location, location, nullptr, type,
                                                             context.getTrivialTypeSourceInfo(type, location),
                                                             clang::SC_None, nullptr);
                parameter->setScopeInfo(0, static_cast<unsigned>(parameters.size()));
                parameters.push_back(parameter);
            }
            declaration->setParams(parameters);
            record->addDecl(declaration);
            declaredMethods.emplace_back(&method, declaration);
        }
        // EN: L-105. `~Mirror() noexcept;`, declared without a body: NativeSharp defines it with the struct's
        //     destructor under the mangled name Clang gives it.
        // ES: L-105. `~Espejo() noexcept;`, declarado sin cuerpo: NativeSharp lo define con el destructor del struct.
        clang::CXXDestructorDecl* destructor = nullptr;
        if (structure.hasDestructor)
        {
            clang::FunctionProtoType::ExtProtoInfo prototype;
            prototype.ExceptionSpec.Type = clang::EST_BasicNoexcept;
            const auto functionType = context.getFunctionType(context.VoidTy, {}, prototype);
            const auto recordType = context.getCanonicalType(context.getCanonicalTagType(record));
            destructor = clang::CXXDestructorDecl::Create(
                context, record, location,
                clang::DeclarationNameInfo(
                    context.DeclarationNames.getCXXDestructorName(clang::CanQualType::CreateUnsafe(recordType)),
                    location),
                functionType, context.getTrivialTypeSourceInfo(functionType, location), false, false, false,
                clang::ConstexprSpecKind::Unspecified);
            destructor->setAccess(clang::AS_public);
            record->addDecl(destructor);
        }
        record->completeDefinition();
        scope->addDecl(record);
        nativeStructMirrors_.emplace(key, record);
        nativeStructMirrorOrder_.push_back(record); // MM1
        const auto& layout = context.getASTRecordLayout(record);
        CppNativeStructLayout mirrored{structure.moduleName,
                                       structure.namespaceSegments,
                                       structure.containingTypes,
                                       structure.name,
                                       static_cast<std::uint64_t>(layout.getSize().getQuantity()),
                                       static_cast<std::uint64_t>(layout.getAlignment().getQuantity()),
                                       {},
                                       {}};
        for (unsigned field = 0; field < layout.getFieldCount(); ++field)
        {
            mirrored.fieldOffsets.push_back(layout.getFieldOffset(field) / context.getCharWidth());
        }
        // MM1: the mangled name of each declared method. / El nombre decorado de cada metodo declarado.
        if (!declaredMethods.empty())
        {
            std::unique_ptr<clang::MangleContext> mangler(createSessionMangleContext(context));
            for (const auto& [method, declaration] : declaredMethods)
            {
                llvm::SmallString<128> symbol;
                llvm::raw_svector_ostream stream(symbol);
                mangler->mangleName(clang::GlobalDecl(declaration), stream);
                mirrored.methodSymbols.emplace_back(method->name, method->parameters.size(), std::string(symbol.str()),
                                                    method->sourceFileId, method->sourceOffset);
            }
        }
        // L-105: the destructor, by the name `~`, in its base and complete variants. / En sus variantes base y
        // completa.
        if (destructor)
        {
            std::unique_ptr<clang::MangleContext> mangler(createSessionMangleContext(context));
            for (const auto kind : {clang::Dtor_Base, clang::Dtor_Complete})
            {
                llvm::SmallString<128> symbol;
                llvm::raw_svector_ostream stream(symbol);
                mangler->mangleName(clang::GlobalDecl(destructor, kind), stream);
                if (std::none_of(mirrored.methodSymbols.begin(), mirrored.methodSymbols.end(),
                                 [&](const auto& entry)
                                 {
                                     return std::get<2>(entry) == symbol.str();
                                 }))
                {
                    mirrored.methodSymbols.emplace_back("~", 0, std::string(symbol.str()), 0, 0);
                }
            }
        }
        nativeStructLayouts_.push_back(std::move(mirrored));
        invalidateAstCachesLocked(false);
        return context.getCanonicalTagType(record);
    }

    struct CachedSnapshots
    {
        bool indexesBuilt = false;
        std::unordered_map<std::string, std::vector<const clang::RecordDecl*>, basic::TransparentStringHash,
                           std::equal_to<>>
            recordsByQualifiedName;
        std::unordered_map<std::string, const clang::TagDecl*, basic::TransparentStringHash, std::equal_to<>> tagsByUsr;
        std::vector<std::pair<const clang::TemplateDecl*, bool>> namespaceTemplates;
        bool templatesByNameBuilt = false;
        std::unordered_map<std::string, std::vector<std::pair<const clang::TemplateDecl*, bool>>,
                           basic::TransparentStringHash, std::equal_to<>>
            templatesByQualifiedName;
        std::unordered_map<unsigned, std::string> fileBufferHashes;
        std::unordered_map<const void*, basic::Sha256Digest> fileBufferDigests;
        std::optional<std::vector<CppSourceFileContent>> sourceFileContents;
        std::shared_ptr<const std::vector<CppRecordDeclaration>> records;
        std::shared_ptr<const std::vector<CppFunctionDeclaration>> freeFunctions;
        std::shared_ptr<const std::vector<CppTypeAliasDeclaration>> typeAliases;
        std::shared_ptr<const std::vector<CppEnumDeclaration>> enums;
        std::optional<std::vector<CppTemplateName>> templates;
        std::shared_ptr<const std::vector<CppGlobalDeclaration>> globals;
        std::unordered_map<std::string, std::optional<CppGlobalDeclaration>, basic::TransparentStringHash,
                           std::equal_to<>>
            evaluatedObjectMacroCache;
        std::optional<std::vector<CppNamespaceDeclaration>> namespaces;
    };

    void invalidateAstCachesLocked(bool astReplaced = false) const
    {
        ++astGeneration_;
        cache_.indexesBuilt = false;
        cache_.recordsByQualifiedName.clear();
        cache_.tagsByUsr.clear();
        cache_.namespaceTemplates.clear();
        cache_.templatesByNameBuilt = false;
        cache_.templatesByQualifiedName.clear();
        cache_.records.reset();
        cache_.freeFunctions.reset();
        cache_.typeAliases.reset();
        cache_.enums.reset();
        cache_.templates.reset();
        cache_.globals.reset();
        cache_.namespaces.reset();
        if (astReplaced)
        {
            cache_.fileBufferHashes.clear();
            cache_.fileBufferDigests.clear();
            cache_.sourceFileContents.reset();
            templateAlternates_.reset();
            makeSharedClassHelpers_.clear();
            makeSharedClassHelperDefs_.clear();
        }
    }

    std::optional<std::string> fileBufferHashLocked(clang::FileID file) const
    {
        if (!ast_)
        {
            return std::nullopt;
        }
        return cachedFileBufferHash(ast_->getSourceManager(), file, cache_.fileBufferHashes);
    }

    void ensureAstIndexesLocked() const
    {
        if (cache_.indexesBuilt || !ast_)
        {
            return;
        }
        cache_.recordsByQualifiedName.clear();
        cache_.tagsByUsr.clear();
        cache_.namespaceTemplates.clear();
        std::unordered_set<const clang::TagDecl*> seenComparable;

        std::function<void(const clang::DeclContext&, unsigned, bool, bool, bool)> walk =
            [&](const clang::DeclContext& scope, unsigned depth, bool collectTags, bool collectComparable,
                bool collectTemplates)
        {
            for (const auto* declaration : scope.decls())
            {
                if (const auto* ns = llvm::dyn_cast<clang::NamespaceDecl>(declaration))
                {
                    const bool anon = ns->isAnonymousNamespace();
                    const bool nextTags = collectTags && depth < 64;
                    const bool nextComparable = collectComparable && !anon;
                    const bool nextTemplates = collectTemplates && !anon;
                    if (nextTags || nextComparable || nextTemplates)
                    {
                        walk(*ns, depth + 1, nextTags, nextComparable, nextTemplates);
                    }
                    continue;
                }
                if (const auto* linkage = llvm::dyn_cast<clang::LinkageSpecDecl>(declaration))
                {
                    const bool nextTags = collectTags && depth < 64;
                    if (nextTags || collectComparable || collectTemplates)
                    {
                        walk(*linkage, depth + 1, nextTags, collectComparable, collectTemplates);
                    }
                    continue;
                }
                if (llvm::isa<clang::ExportDecl>(declaration))
                {
                    const bool nextTags = collectTags && depth < 64;
                    if (nextTags || collectTemplates)
                    {
                        walk(*llvm::cast<clang::DeclContext>(declaration), depth + 1, nextTags, false,
                             collectTemplates);
                    }
                    continue;
                }
                if (const auto* classTemplate = llvm::dyn_cast<clang::ClassTemplateDecl>(declaration))
                {
                    if (collectTemplates && !classTemplate->isInvalidDecl() && classTemplate->getTemplatedDecl())
                    {
                        cache_.namespaceTemplates.emplace_back(classTemplate, false);
                    }
                    if (collectTags || collectComparable)
                    {
                        for (const auto* specialization : classTemplate->specializations())
                        {
                            if (specialization->isInvalidDecl())
                            {
                                continue;
                            }
                            if (collectTags)
                            {
                                if (auto usr = declarationUsr(specialization))
                                {
                                    cache_.tagsByUsr.try_emplace(std::move(*usr), specialization);
                                }
                            }
                            const bool complete = specialization->isCompleteDefinition();
                            const bool nextTags = collectTags && complete && depth < 64;
                            const bool nextComparable =
                                collectComparable && complete && cppSpecializationName(*specialization).has_value();
                            if (nextComparable && seenComparable.insert(specialization->getCanonicalDecl()).second)
                            {
                                cache_.recordsByQualifiedName[cppSpecializationQualifiedName(*specialization)]
                                    .push_back(specialization->getDefinition());
                            }
                            if (nextTags || nextComparable)
                            {
                                walk(*specialization, depth + 1, nextTags, nextComparable, false);
                            }
                        }
                    }
                    continue;
                }
                if (collectTemplates)
                {
                    if (const auto* aliasTemplate = llvm::dyn_cast<clang::TypeAliasTemplateDecl>(declaration);
                        aliasTemplate && !aliasTemplate->isInvalidDecl() && aliasTemplate->getTemplatedDecl())
                    {
                        cache_.namespaceTemplates.emplace_back(aliasTemplate, false);
                        continue;
                    }
                    if (const auto* functionTemplate = llvm::dyn_cast<clang::FunctionTemplateDecl>(declaration);
                        functionTemplate && !functionTemplate->isInvalidDecl() &&
                        !llvm::isa<clang::CXXMethodDecl>(functionTemplate->getTemplatedDecl()))
                    {
                        cache_.namespaceTemplates.emplace_back(functionTemplate, true);
                        continue;
                    }
                }
                const auto* tag = llvm::dyn_cast<clang::TagDecl>(declaration);
                if (!tag)
                {
                    continue;
                }
                bool recurseTags = false;
                if (collectTags && !tag->isDependentContext() && !tag->isInvalidDecl())
                {
                    if (auto usr = declarationUsr(tag))
                    {
                        cache_.tagsByUsr.try_emplace(std::move(*usr),
                                                     tag->getDefinition() ? tag->getDefinition() : tag);
                    }
                    if (const auto* cxxRecord = llvm::dyn_cast<clang::CXXRecordDecl>(tag);
                        cxxRecord && cxxRecord->isThisDeclarationADefinition() && depth < 64)
                    {
                        recurseTags = true;
                    }
                }
                const clang::RecordDecl* comparableTarget = nullptr;
                if (collectComparable)
                {
                    if (const auto* record = llvm::dyn_cast<clang::RecordDecl>(tag);
                        record && !record->isImplicit() && !record->isDependentContext() &&
                        !llvm::isa<clang::ClassTemplateSpecializationDecl>(record) &&
                        seenComparable.insert(record->getCanonicalDecl()).second)
                    {
                        if (const auto* definition = record->getDefinition())
                        {
                            record = definition;
                        }
                        if (record->isCompleteDefinition())
                        {
                            cache_.recordsByQualifiedName[record->getQualifiedNameAsString()].push_back(record);
                            comparableTarget = record;
                        }
                    }
                }
                if (recurseTags && comparableTarget == tag)
                {
                    walk(*llvm::cast<clang::DeclContext>(tag), depth + 1, true, true, false);
                }
                else
                {
                    if (recurseTags)
                    {
                        walk(*llvm::cast<clang::DeclContext>(tag), depth + 1, true, false, false);
                    }
                    if (comparableTarget)
                    {
                        walk(*comparableTarget, depth + 1, false, true, false);
                    }
                }
            }
        };

        walk(*ast_->getASTContext().getTranslationUnitDecl(), 0, true, true, true);
        cache_.indexesBuilt = true;
    }

    const std::vector<const clang::RecordDecl*>& findComparableRecordsLocked(std::string_view name) const
    {
        static const std::vector<const clang::RecordDecl*> empty;
        ensureAstIndexesLocked();
        const auto found = cache_.recordsByQualifiedName.find(name);
        return found == cache_.recordsByQualifiedName.end() ? empty : found->second;
    }

    const clang::TagDecl* findTagByUsrLocked(std::string_view usr) const
    {
        ensureAstIndexesLocked();
        const auto found = cache_.tagsByUsr.find(usr);
        return found == cache_.tagsByUsr.end() ? nullptr : found->second;
    }

    void ensureTemplatesByNameLocked() const
    {
        ensureAstIndexesLocked();
        if (cache_.templatesByNameBuilt)
        {
            return;
        }
        cache_.templatesByQualifiedName.clear();
        for (const auto& [declaration, isFunction] : cache_.namespaceTemplates)
        {
            for (const auto& name : allTemplateNames(*declaration))
            {
                cache_.templatesByQualifiedName[name].emplace_back(declaration, isFunction);
            }
        }
        cache_.templatesByNameBuilt = true;
    }

    template <class Visitor> void visitNamespaceTemplates(Visitor&& visitor) const
    {
        ensureAstIndexesLocked();
        for (const auto& [declaration, isFunction] : cache_.namespaceTemplates)
        {
            visitor(*declaration, isFunction);
        }
    }

    mutable std::mutex mutex_;
    CppSessionOptions options_;
    std::vector<CppSessionDiagnostic> diagnostics_;
    // SE1: see CppInteropSession::cppInstantiationFailures.
    mutable std::vector<CppInstantiationFailure> instantiationFailures_;
    // T19-003: a translation unit adopted in a const reparse reports to it again. / Una unidad adoptada en un
    //     nuevo analisis const vuelve a informarle.
    mutable detail::DiagnosticCollector consumer_;
    // EN: T19-003. The diagnostics of the reparses that add macro wrappers; a translation unit adopted from one
    //     reports to consumer_ again. Declared before ast_, which borrows the consumer while it is parsed.
    // ES: T19-003. Los diagnosticos de los nuevos analisis que agregan envoltorios de macros; una unidad adoptada
    //     de uno vuelve a informar a consumer_. Se declara antes de ast_, que toma prestado el consumidor.
    mutable std::vector<CppSessionDiagnostic> macroWrapperDiagnostics_;
    mutable detail::DiagnosticCollector macroWrapperConsumer_{macroWrapperDiagnostics_};
    // Destroy before consumer_: Clang's diagnostic engine borrows the consumer.
    // T19-003: replaced by the reparse that adds a macro wrapper. / Lo reemplaza el analisis con un envoltorio.
    mutable std::unique_ptr<clang::ASTUnit> ast_;
    // T12-004: the analyzed source, reparsed with the member adapters appended.
    // T19-003: also with the macro wrappers. / Tambien con los envoltorios de macros.
    mutable std::string source_;
    // C2-03: brace-initializer elements: element name -> (C type, macro). / Elementos de listas entre llaves.
    mutable std::map<std::string, std::pair<std::string, std::string>> braceElements_;
    // T19-003: the input as read, without wrappers. / La entrada como se leyo, sin envoltorios.
    std::string originalSource_;
    // EN: T19-003. The wrapper of each expanded C function-like macro call, by macro name and argument types, and
    //     the macro each wrapper expands.
    // ES: T19-003. El envoltorio de cada llamada expandida a una macro de funcion C, por nombre de macro y tipos
    //     de los argumentos, y la macro que expande cada envoltorio.
    mutable std::map<std::string, std::string> macroWrapperByCall_;
    mutable std::map<std::string, std::string> macroOfWrapper_;
    // T19-003: which parameters of each wrapper stand for lvalue arguments. / Que parametros son argumentos lvalue.
    mutable std::map<std::string, std::vector<bool>> macroWrapperReferences_;
    mutable std::vector<AcceptedMacroWrapper> acceptedMacroWrappers_;
    mutable std::unordered_set<std::string> acceptedMacroWrapperNames_;
    mutable std::unordered_map<std::string, std::size_t, basic::TransparentStringHash, std::equal_to<>>
        acceptedMacroWrapperByExternalSymbol_;
    // EN: T19-003. The internal constant that holds the value of each C object-like macro with a pointer, string or
    //     record value, and the typedef of each one that names a type, with the macro each one stands for.
    // ES: T19-003. La constante interna que guarda el valor de cada macro de objeto C con valor puntero, cadena o
    //     record, y el typedef de cada una que nombra un tipo, con la macro que representa cada uno.
    mutable std::map<std::string, std::string> macroOfStorage_;
    // T19-041: accessor -> (macro, lvalue). / Accesora -> (macro, lvalue).
    mutable std::map<std::string, std::pair<std::string, bool>> macroOfAccessor_;
    mutable std::map<std::string, std::string> macroOfType_;

    // EN: T19-003. The template instantiations NativeSharp requested, repeated after a reparse that adds a C++
    //     macro wrapper, because the new translation unit starts without them.
    // ES: T19-003. Las instanciaciones de plantillas que pidio NativeSharp, repetidas tras un nuevo analisis que
    //     agrega un envoltorio de macro C++, porque la nueva unidad empieza sin ellas.
    struct TemplateUse
    {
        std::string name;
        bool function = false;
        std::vector<CppTemplateArgument> arguments;
    };

    bool instantiateRecordAliasTargetLocked(std::string_view qualifiedAliasName) const
    {
        if (!ast_ || !ast_->hasSema() || !ast_->getASTContext().getLangOpts().CPlusPlus ||
            options_.macroExpansionOnly || qualifiedAliasName.empty())
        {
            return false;
        }
        auto& context = ast_->getASTContext();
        auto& sema = postParseSema();
        const clang::TypedefNameDecl* found = nullptr;
        std::function<void(const clang::DeclContext&)> search = [&](const clang::DeclContext& scope)
        {
            if (found)
            {
                return;
            }
            for (const auto* declaration : scope.decls())
            {
                if (found)
                {
                    return;
                }
                if (llvm::isa<clang::NamespaceDecl>(declaration) || llvm::isa<clang::LinkageSpecDecl>(declaration) ||
                    llvm::isa<clang::ExportDecl>(declaration))
                {
                    search(*llvm::cast<clang::DeclContext>(declaration));
                    continue;
                }
                if (const auto* record = llvm::dyn_cast<clang::CXXRecordDecl>(declaration))
                {
                    if (record->isThisDeclarationADefinition() && !record->isDependentContext() &&
                        !llvm::isa<clang::ClassTemplateSpecializationDecl>(record) &&
                        !record->getDescribedClassTemplate())
                    {
                        search(*record);
                    }
                    continue;
                }
                if (const auto* alias = llvm::dyn_cast<clang::TypedefNameDecl>(declaration);
                    alias && !alias->isInvalidDecl() && alias->getQualifiedNameAsString() == qualifiedAliasName)
                {
                    found = alias;
                    return;
                }
            }
        };
        search(*context.getTranslationUnitDecl());
        if (!found)
        {
            return false;
        }
        clang::QualType type = found->getUnderlyingType();
        for (int depth = 0; depth < 32 && !type.isNull(); ++depth)
        {
            type = type.getCanonicalType();
            if (type->isDependentType())
            {
                return false;
            }
            if (const auto* ptr = type->getAs<clang::PointerType>())
            {
                type = ptr->getPointeeType();
                continue;
            }
            if (const auto* ref = type->getAs<clang::ReferenceType>())
            {
                type = ref->getPointeeType();
                continue;
            }
            if (const auto* arr = context.getAsArrayType(type))
            {
                type = arr->getElementType();
                continue;
            }
            break;
        }
        auto* record = type.isNull() ? nullptr : type->getAsCXXRecordDecl();
        if (!record)
        {
            return false;
        }
        if (!llvm::isa<clang::ClassTemplateSpecializationDecl>(record) && !record->getInstantiatedFromMemberClass())
        {
            return false;
        }
        clang::SourceLocation location = found->getLocation();
        if (const auto* spec = llvm::dyn_cast<clang::ClassTemplateSpecializationDecl>(record);
            spec && spec->getSpecializedTemplate() && spec->getSpecializedTemplate()->getLocation().isValid())
        {
            location = spec->getSpecializedTemplate()->getLocation();
        }
        auto& diagnostics = sema.getDiagnostics();
        const bool suppressed = diagnostics.getSuppressAllDiagnostics();
        diagnostics.setSuppressAllDiagnostics(true);
        const bool completed = record->hasDefinition() || sema.isCompleteType(location, type);
        diagnostics.setSuppressAllDiagnostics(suppressed);
        if (!completed)
        {
            return false;
        }
        const auto* def = record->getDefinition();
        if (!def || def->isInvalidDecl())
        {
            return false;
        }
        std::vector<const clang::CXXRecordDecl*> touched;
        instantiateNamedSpecializations(context, sema, type, location, &touched);
        recordTouchedRecordLocked(def);
        for (const auto* rec : touched)
        {
            recordTouchedRecordLocked(rec);
        }
        if (std::find(recordAliasInstantiations_.begin(), recordAliasInstantiations_.end(), qualifiedAliasName) ==
            recordAliasInstantiations_.end())
        {
            recordAliasInstantiations_.emplace_back(qualifiedAliasName);
        }
        invalidateAstCachesLocked(false);
        return true;
    }

    bool instantiateRecordAliasTarget(std::string_view qualifiedAliasName) const override
    {
        std::lock_guard lock(mutex_);
        lastMutation_ = {};
        return instantiateRecordAliasTargetLocked(qualifiedAliasName);
    }

    void recordTouchedRecordLocked(const clang::RecordDecl* record) const
    {
        if (!record)
        {
            return;
        }
        if (const auto* def = record->getDefinition())
        {
            record = def;
        }
        if (record->isInvalidDecl())
        {
            return;
        }
        if (const auto usr = declarationUsr(record); usr && !usr->empty())
        {
            lastMutation_.recordUsrs.push_back(*usr);
        }
        for (const auto* member : record->decls())
        {
            if (const auto* nested = llvm::dyn_cast<clang::CXXRecordDecl>(member);
                nested && !nested->isImplicit() && nested->isCompleteDefinition() && !nested->isDependentContext() &&
                !nested->isInvalidDecl())
            {
                recordTouchedRecordLocked(nested);
            }
        }
    }

    mutable std::vector<TemplateUse> templateUses_;
    mutable std::vector<CppNativeStruct> makeSharedClassStructures_;
    mutable std::map<std::string, const clang::FunctionDecl*> makeSharedClassHelpers_;
    mutable std::vector<std::string> makeSharedClassHelperDefs_;
    mutable std::vector<std::string> recordAliasInstantiations_;

    struct TemplateDeduction
    {
        std::string name;
        std::vector<CppTemplateArgument> arguments;
        std::vector<CppTemplateArgument> explicitArguments;
    };

    mutable std::vector<TemplateDeduction> templateDeductions_;
    // T6: the USRs of the constructor template specializations deduced for constructions. / Las especializaciones
    //     de constructores plantilla deducidas para construcciones.
    mutable std::set<std::string> deducedConstructorUsrs_;
    // SC1: the translation-unit scope Sema uses after the parse, and the translation unit it was made for.
    mutable std::unique_ptr<clang::Scope> translationUnitScope_;
    mutable const clang::ASTUnit* translationUnitScopeOwner_ = nullptr;
    std::string inputPath_;

    // AB0 S6 (T103): a .pch built from source_ for the snippet compilations: its path, the digest of the source_
    //     it was built from, and the AST generation at that time. Valid only while both still match.
    struct SnippetPch
    {
        std::filesystem::path path;
        basic::Sha256Digest sourceDigest{};
        std::uint64_t generation = 0;
        // AB0 V1 (C2): found on disk from an earlier run instead of built by this one.
        bool reused = false;
    };

    mutable std::optional<SnippetPch> snippetPch_;
    // AB0 V1 (C2): whether the snippet .pch directory of the options was created already.
    mutable bool snippetPchDirectoryReady_ = false;
    // AB0 V1 (C2 for the probes): the .pch of originalSource_ the read-only probes compile over, the build still
    //     running (if any), the options it is built with, whether an earlier run left it, and whether it is usable
    //     (0 not known yet, 1 usable, -1 not). See runSourceProbeLocked.
    std::filesystem::path probePchPath_;
    mutable std::shared_future<bool> probePchBuild_;
    CppSessionOptions probePchOptions_;
    bool probePchReused_ = false;
    mutable int probePchState_ = 0;
    std::optional<basic::Sha256Digest> preprocessingFingerprint_;
    // T13-005: the function template specializations NativeSharp requested. / Las que pidio NativeSharp.
    mutable CppFunctionSpecializationNames functionSpecializationNames_;
    // T13-007: the mirrors of NativeSharp structs, by qualified C++ name. / Los espejos, por nombre C++.
    mutable std::map<std::string, clang::CXXRecordDecl*> nativeStructMirrors_;
    // MM1: the mirrors in the order they were completed, for the source of the member adapters. / Los espejos en el
    //     orden en que se completaron, para la fuente de los adaptadores de miembro.
    mutable std::vector<clang::CXXRecordDecl*> nativeStructMirrorOrder_;
    // L-096: the opaque mirrors of NativeSharp classes. / Los espejos opacos de clases NativeSharp.
    mutable std::vector<clang::CXXRecordDecl*> nativeClassMirrors_;
    // L-101: the mirrors of NativeSharp enums, by qualified C++ name, and in creation order. / Los espejos de enums.
    mutable std::map<std::string, clang::EnumDecl*> nativeEnumMirrors_;
    mutable std::vector<clang::EnumDecl*> nativeEnumMirrorOrder_;
    mutable std::vector<CppNativeStructLayout> nativeStructLayouts_;
    // T14-002: the macros evaluated once per session. / Las macros, evaluadas una vez por sesion.
    mutable std::optional<MacroConstants> macroConstants_;
    // T19-005: the names using-declarations, directives and namespace aliases give to templates.
    // T19-005: los nombres que dan a las plantillas las declaraciones y directivas using y los alias de namespace.
    mutable std::optional<std::multimap<const clang::Decl*, std::string>> templateAlternates_;
    mutable std::uint64_t astGeneration_ = 0;
    // AB0 S4 (T094): the deferred-definition index of ast_'s context, kept while its key holds (generation, AST
    //     allocations, errors; CppVagueLinkageIndex.h). Reached through vagueLinkageIndexLocked().
    mutable CppVagueLinkageIndex vagueLinkageIndex_;
    mutable CachedSnapshots cache_;
    mutable MutationRecord lastMutation_;
    CppSessionState state_ = CppSessionState::Closed;
};
} // namespace

CppSessionOpenResult CppClangSessionFactory::open(CppSessionOptions options, CppCancellationToken cancellation)
{
    auto session = std::make_unique<ClangSession>(std::move(options));
    auto failure = session->initialize(cancellation);
    if (!failure.phase.empty())
    {
        return failure;
    }
    return std::unique_ptr<CppInteropSession>(std::move(session));
}
} // namespace nativesharp::interop
