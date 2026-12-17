#include "nativesharp/Language/PointerLevelQualifiers.h"
#include "nativesharp/Frontend/ProjectNameLookup.h"
#include "nativesharp/Frontend/CppAliasBuiltinType.h"
#include "nativesharp/Frontend/CppAliasArrayType.h"
#include "nativesharp/Frontend/CppAliasEnumType.h"
#include "nativesharp/Frontend/CppAliasFunctionType.h"
#include "nativesharp/Frontend/CppAliasRecordType.h"
#include "nativesharp/Frontend/QualifiedNamespaceTarget.h"
#include "nativesharp/Frontend/ProjectGenericModel.h"
#include "../Internal/LookupEnvironment.h"
#include "../Internal/ProjectNameLookupFrame.h"

#include "nativesharp/Frontend/QualifiedNameLadder.h"

#include "nativesharp/AST/AstNode.h"
#include "nativesharp/AST/AstNodeKind.h"
#include "nativesharp/Compilation/PartialTypeAggregator.h"
#include "nativesharp/Diagnostics/DiagnosticEngine.h"
#include "nativesharp/Diagnostics/DiagnosticId.h"
#include "nativesharp/Diagnostics/DiagnosticSeverity.h"
#include "nativesharp/Driver/CompilationWorkerPool.h"
#include "nativesharp/Language/GenericSemantics.h"
#include "nativesharp/Language/AbiSemantics.h"
#include "nativesharp/Lexer/TokenKind.h"

#include <algorithm>
#include <array>
#include <cctype>
#include <charconv>
#include <deque>
#include <filesystem>
#include <functional>
#include <iterator>
#include <memory>
#include <sstream>
#include <unordered_set>
#include <utility>

namespace nativesharp::frontend
{
namespace
{
std::vector<ast::TypeModifierSyntax> cppPointerModifiers(const interop::CppType& type)
{
    const interop::CppType* current = &type;
    while (current && current->kind == interop::CppTypeKind::Array)
    {
        current = current->element.get();
    }
    std::vector<ast::TypeModifierSyntax> result;
    while (current && current->kind == interop::CppTypeKind::Pointer)
    {
        ast::TypeModifierSyntax modifier;
        modifier.importedCRestrict = current->isRestrict;
        result.push_back(modifier);
        current = current->element.get();
    }
    std::reverse(result.begin(), result.end());
    return result;
}

std::string joinSegments(std::span<const std::string> segments)
{
    std::string result;
    for (const std::string& segment : segments)
    {
        if (!result.empty())
        {
            result.push_back('.');
        }
        result += segment;
    }
    return result;
}

std::string appendQualified(std::span<const std::string> prefix, const std::string& suffix)
{
    std::string result = joinSegments(prefix);
    if (!result.empty() && !suffix.empty())
    {
        result.push_back('.');
    }
    result += suffix;
    return result;
}
} // namespace

void ProjectNameLookup::predeclareNamespaceFunction(const ProjectSyntaxUnit& unit, const ast::AstNode* node,
                                                    const std::vector<std::string>& namespaceSegments,
                                                    const std::string& sourcePath, UnitDeclarationIndex& index)
{
    index.namespaceFunctions.push_back(NamespaceFunctionDeclaration{
        node->tokenKind() == lexer::TokenKind::KwPublic ? NamespaceFunctionAccessibility::Public
                                                        : NamespaceFunctionAccessibility::Internal,
        unit.projectOrdinal(), unit.sourceOrdinal(), unit.fileId(), node->range(), node, sourcePath,
        std::string(unit.moduleName()), joinSegments(namespaceSegments), node->text(), node->first() != nullptr,
        unit.isPrecompiled()});
}

void ProjectNameLookup::predeclareNamespaceState(const ProjectSyntaxUnit& unit, const ast::AstNode* node,
                                                 const std::vector<std::string>& namespaceSegments,
                                                 const std::string& sourcePath, UnitDeclarationIndex& index)
{
    index.namespaceStates.push_back(NamespaceStateDeclaration{
        node->tokenKind() == lexer::TokenKind::KwPublic ? NamespaceFunctionAccessibility::Public
                                                        : NamespaceFunctionAccessibility::Internal,
        unit.projectOrdinal(), unit.sourceOrdinal(), unit.fileId(), node->range(), node, sourcePath,
        std::string(unit.moduleName()), joinSegments(namespaceSegments), node->text(), node->flag(),
        unit.isPrecompiled()});
}

void ProjectNameLookup::bindTypeSyntax(const ProjectSyntaxUnit& unit, const ast::TypeSyntax* syntax,
                                       const std::vector<std::string>& namespaceSegments,
                                       const LookupEnvironment& environment, diagnostics::DiagnosticEngine& diagnostics,
                                       UnitBindingIndex& index)
{
    if (syntax == nullptr || index.bindingBySyntax.contains(syntax))
    {
        return;
    }
    if (syntax->typeArguments().empty() && !syntax->isFunction() && !syntax->isTuple() &&
        std::find(environment.openConstraintParameters.begin(), environment.openConstraintParameters.end(),
                  syntax->baseName()) != environment.openConstraintParameters.end())
    {
        return;
    }
    std::string constType;
    std::string constValue;
    if (language::parseConstGenericArgumentMarker(syntax->baseName(), constType, constValue))
    {
        return;
    }
    // `var`'s marker TypeSyntax (see Parser::parseVariableDeclaration) has no real named type to
    // resolve -- its real type is inferred entirely from the initializer expression, inside
    // ProjectMethodBodyModel::analyzeVariable, which never looks this binding up. Binding it here
    // like an ordinary identifier type would incorrectly report "unknown type name 'var'" (there
    // is, correctly, no class/interface/struct actually named "var").
    if (syntax->baseTokenKind() == lexer::TokenKind::KwVar)
    {
        return;
    }
    // A substituted syntax may be rebound only to an actually written argument that was
    // independently resolved in its own lexical scope during the argument prepass.
    if (!genericArgumentPrepass_ && genericModel_ != nullptr)
    {
        const ast::TypeSyntax* source = syntax;
        std::unordered_set<const ast::TypeSyntax*> visited;
        while (source != nullptr && visited.insert(source).second)
        {
            source = genericModel_->substitutedTypeCloneSource(source);
            if (source == nullptr)
            {
                break;
            }
            const auto original = authoredGenericArgumentBindings_.find(source);
            if (original == authoredGenericArgumentBindings_.end())
            {
                continue;
            }
            const TypeNameBinding& proof = original->second;
            if (proof.kind != TypeNameBindingKind::Resolved || !proof.targetTypeOrdinal.has_value() ||
                *proof.targetTypeOrdinal >= namedTypes_.size())
            {
                break;
            }
            if (source->baseName() != syntax->baseName())
            {
                // An alias can be expanded between the authored syntax and this clone. The
                // differing spelling is safe only when the exact resolved nominal identity
                // independently agrees with the source site's successful lexical binding.
                const std::string* identity = genericModel_->resolvedTypeIdentity(syntax);
                if (identity == nullptr || *identity != "type:" + namedTypes_[*proof.targetTypeOrdinal].identity.key())
                {
                    break;
                }
            }
            bindChildTypeSyntaxes(unit, syntax, namespaceSegments, environment, diagnostics, index);
            TypeNameBinding binding = proof;
            binding.syntax = syntax;
            binding.fileId = unit.fileId();
            binding.writtenName = syntax->baseName();
            const std::size_t ordinal = index.bindings.size();
            index.bindings.push_back(std::move(binding));
            index.bindingBySyntax.emplace(syntax, ordinal);
            return;
        }
    }
    // The name the programmer actually WROTE, captured before any expansion: diagnostics and the
    // binding record must keep saying `PointAlias`, not the type it turned out to mean.
    const std::string writtenName = syntax->baseName();
    expandTypeAlias(syntax, environment, diagnostics);
    const CppImportedTypeAlias* expandedAlias = nullptr;
    if (!expandCppTypeAlias(unit, syntax, namespaceSegments, environment, diagnostics, expandedAlias))
    {
        return;
    }
    bindChildTypeSyntaxes(unit, syntax, namespaceSegments, environment, diagnostics, index);
    // The generic discovery phase checks the template name and arity, but an
    // open instance has no nominal specialization to bind in this phase.
    for (const ast::TypeSyntax* argument : syntax->typeArguments())
    {
        if (argument != nullptr && argument->typeArguments().empty() &&
            std::find(environment.openConstraintParameters.begin(), environment.openConstraintParameters.end(),
                      argument->baseName()) != environment.openConstraintParameters.end())
        {
            return;
        }
    }
    // Stage 52 fix: a generic type argument substituted into a specialization cloned from a
    // referenced project's template (e.g. List<MyOwnClass> where List<T> lives in a shared
    // library) carries an explicit origin-project override -- see TypeSyntax::originProjectOrdinal
    // for the full explanation. Fall back to the enclosing unit's own project ordinal for every
    // ordinary (non-substituted) type syntax node, exactly as before.
    const std::size_t effectiveProjectOrdinal = syntax->originProjectOrdinal().value_or(unit.projectOrdinal());
    const std::vector<std::string> effectiveNamespaceSegments = effectiveTypeNamespace(syntax, namespaceSegments);
    TypeNameBinding binding;
    binding.syntax = syntax;
    binding.projectOrdinal = effectiveProjectOrdinal;
    binding.fileId = unit.fileId();
    binding.namespaceName = joinSegments(effectiveNamespaceSegments);
    binding.writtenName = writtenName;
    binding.expandedCppAlias = expandedAlias;
    binding.enclosingTypeOrdinals = environment.enclosingTypeOrdinals;
    const bool portableSimd = syntax->baseName() == "simd" || syntax->baseName() == "mask";
    if (isBuiltinTypeSurface(syntax, portableSimd))
    {
        validateBuiltinTypeBinding(syntax, portableSimd, binding, diagnostics);
    }
    else
    {
        resolveTypeNameBinding(unit, syntax, effectiveNamespaceSegments, environment, binding, diagnostics);
    }
    const std::size_t ordinal = index.bindings.size();
    index.bindings.push_back(std::move(binding));
    index.bindingBySyntax.emplace(syntax, ordinal);
}

bool ProjectNameLookup::expandCppTypeAlias(const ProjectSyntaxUnit& unit, const ast::TypeSyntax* syntax,
                                           const std::vector<std::string>& namespaceSegments,
                                           const LookupEnvironment& environment,
                                           diagnostics::DiagnosticEngine& diagnostics,
                                           const CppImportedTypeAlias*& expandedAlias) const
{
    if (cppAliasesByDottedName_.empty() || syntax->isFunction() ||
        lexer::isBuiltinTypeKeyword(syntax->baseTokenKind()) || !syntax->typeArguments().empty())
    {
        return true;
    }
    const auto owner = syntax->originProjectOrdinal().value_or(unit.projectOrdinal());
    if (owner >= modules_.size())
    {
        return true;
    }
    const auto effectiveNamespace = effectiveTypeNamespace(syntax, namespaceSegments);
    const auto enclosing = enclosingTypeSpellings(environment);
    QualifiedNameSite site;
    site.namespaceSegments = effectiveNamespace;
    site.enclosingTypeNames = enclosing;
    site.importedNamespaces = environment.importedNamespaces;
    site.aliases = &environment.aliases;
    const auto report = [&](diagnostics::DiagnosticId id, const std::string& message)
    {
        diagnostics.report(id, diagnostics::DiagnosticSeverity::Error, syntax->range(), message);
        return false;
    };
    const auto isAliasVisible = [&](const CppImportedTypeAlias& alias)
    {
        return !alias.declaration.insideAnonymousNamespace &&
               (alias.projectOrdinal == owner || isProjectVisible(owner, alias.projectOrdinal));
    };
    for (const auto& rung : qualifiedNameLadder(site, syntax->baseName()))
    {
        // EN: T08-D10. A template transported from a precompiled producer resolves C typedefs in that producer's
        //     catalogue: when every candidate of the owning project comes from its precompiled C catalogue, the
        //     homonymous typedefs of other libraries are not candidates. Code of a live project (with or without
        //     its own headers) keeps the ambiguity, as with C enum constants and `static` globals.
        // ES: T08-D10. Una plantilla transportada de un productor precompilado resuelve los typedef C en el catalogo
        //     de ese productor: si todas las candidatas del proyecto duenio vienen de su catalogo C precompilado,
        //     los typedef homonimos de otras bibliotecas no son candidatos. El codigo de un proyecto vivo (con o
        //     sin encabezados propios) conserva la ambiguedad, como las constantes enum C y las globales `static`.
        bool ownerCatalogOnly = false;
        bool ownerLive = false;
        for (const auto& spelling : rung.spellings)
        {
            const auto bucket = cppAliasesByDottedName_.find(spelling);
            if (bucket == cppAliasesByDottedName_.end())
            {
                continue;
            }
            for (const std::size_t aliasIndex : bucket->second)
            {
                const auto& alias = cppImportedTypeAliases_[aliasIndex];
                if (alias.projectOrdinal == owner && isAliasVisible(alias))
                {
                    if (alias.fromPrecompiledCatalog)
                    {
                        ownerCatalogOnly = true;
                    }
                    else
                    {
                        ownerLive = true;
                    }
                }
            }
        }
        if (ownerLive)
        {
            ownerCatalogOnly = false;
        }
        const CppImportedTypeAlias* selected = nullptr;
        std::string selectedName;
        std::optional<std::string> knownAliasUsr;
        std::optional<std::string> knownRecordUsr;
        std::optional<std::string> knownEnumUsr;
        bool conflictingRecordUsr = false;
        bool conflictingEnumUsr = false;
        std::vector<std::size_t> nativeCandidates;
        for (const auto& spelling : rung.spellings)
        {
            const auto native = findExactTypeCandidates(owner, spelling, false);
            for (const auto ordinal : native)
            {
                if (std::find(nativeCandidates.begin(), nativeCandidates.end(), ordinal) == nativeCandidates.end())
                {
                    nativeCandidates.push_back(ordinal);
                }
            }
            const auto bucket = cppAliasesByDottedName_.find(spelling);
            if (bucket == cppAliasesByDottedName_.end())
            {
                continue;
            }
            for (const std::size_t aliasIndex : bucket->second)
            {
                const auto& alias = cppImportedTypeAliases_[aliasIndex];
                if (!isAliasVisible(alias))
                {
                    continue;
                }
                if (ownerCatalogOnly && alias.projectOrdinal != owner)
                {
                    continue;
                }
                const std::string& qualified = spelling;
                // EN: T08-D26. Canonical identity of the C record or enum with this USR (and name, when given) in a
                //     project: its reconciled identity when it names a live or precompiled type of another project.
                // ES: T08-D26. Identidad canonica del record o enum C con este USR (y nombre, si se da) en un
                //     proyecto: su identidad conciliada cuando nombra un tipo vivo o precompilado de otro proyecto.
                const auto canonicalCType = [&](std::size_t project, std::string_view name,
                                                const std::optional<std::string>& usr) -> std::optional<std::string>
                {
                    if (!usr || usr->empty())
                    {
                        return std::nullopt;
                    }
                    const auto found = cppImportedTypesByUsr_.find(*usr);
                    if (found == cppImportedTypesByUsr_.end())
                    {
                        return std::nullopt;
                    }
                    for (const std::size_t idx : found->second)
                    {
                        const auto& type = cppImportedTypes_[idx];
                        if (type.projectOrdinal == project &&
                            (name.empty() || type.identity.fullyQualifiedName() == name))
                        {
                            return type.reconciledIdentityKey.value_or(type.identity.key());
                        }
                    }
                    return std::nullopt;
                };
                const auto reconciledRecordAlias = [&]()
                {
                    if (!selected || selected->projectOrdinal == alias.projectOrdinal ||
                        !selected->declaration.clangUsr || !alias.declaration.clangUsr ||
                        selected->declaration.clangUsr->empty() || alias.declaration.clangUsr->empty())
                    {
                        return false;
                    }
                    if (selected->declaration.clangUsr != alias.declaration.clangUsr)
                    {
                        const std::string suffix = "@T@" + alias.declaration.name;
                        const auto fileTypedef = [&](const std::string& value)
                        {
                            return value.size() > suffix.size() + 2 && value.compare(0, 2, "c:") == 0 &&
                                   value.compare(value.size() - suffix.size(), suffix.size(), suffix) == 0;
                        };
                        if (qualified != alias.declaration.name || !fileTypedef(*selected->declaration.clangUsr) ||
                            !fileTypedef(*alias.declaration.clangUsr))
                        {
                            return false;
                        }
                    }
                    const auto a = cppAliasRecordType(selected->declaration.underlyingType);
                    const auto b = cppAliasRecordType(alias.declaration.underlyingType);
                    const auto ea = cppAliasEnumType(selected->declaration.underlyingType);
                    const auto eb = cppAliasEnumType(alias.declaration.underlyingType);
                    std::string name;
                    std::optional<std::string> usr;
                    if (a && b && a->canonicalName == b->canonicalName && a->clangUsr && a->clangUsr == b->clangUsr)
                    {
                        name = a->canonicalName;
                        usr = a->clangUsr;
                    }
                    else if (ea && eb && ea->name == eb->name && ea->clangUsr && ea->clangUsr == eb->clangUsr)
                    {
                        name = ea->name;
                        usr = ea->clangUsr;
                    }
                    else
                    {
                        return false;
                    }
                    // EN: Both aliases name the same canonical type: a live type reconciled with a precompiled one,
                    //     or two equivalent declarations of precompiled producers (T08-D26).
                    // ES: Los dos alias nombran el mismo tipo canonico: un tipo vivo conciliado con uno precompilado,
                    //     o dos declaraciones equivalentes de productores precompilados (T08-D26).
                    const auto left = canonicalCType(selected->projectOrdinal, name, usr);
                    const auto right = canonicalCType(alias.projectOrdinal, name, usr);
                    return left && right && *left == *right;
                };
                const auto reconciliationDetails = [&]()
                {
                    std::string details;
                    for (const auto& type : cppImportedTypes_)
                    {
                        if (type.identity.name() == syntax->baseName())
                        {
                            details += " [" + std::to_string(type.projectOrdinal) + ":" + type.identity.key() +
                                       ",usr=" + type.clangUsr.value_or("<none>") +
                                       ",target=" + type.reconciledIdentityKey.value_or("<none>") + "]";
                        }
                    }
                    return details;
                };
                const auto compatibleFunctionAlias = [&]()
                {
                    if (!selected || !selected->declaration.clangUsr || !alias.declaration.clangUsr ||
                        selected->declaration.clangUsr->empty() || alias.declaration.clangUsr->empty())
                    {
                        return false;
                    }
                    if (std::find(selected->equivalentRecordFunctionAliases.begin(),
                                  selected->equivalentRecordFunctionAliases.end(),
                                  std::make_pair(alias.projectOrdinal, alias.referenceIndex)) !=
                        selected->equivalentRecordFunctionAliases.end())
                    {
                        return true;
                    }
                    const auto a = cppAliasFunctionType(selected->declaration.underlyingType);
                    const auto b = cppAliasFunctionType(alias.declaration.underlyingType);
                    if (!a || !b || a->callingConvention != b->callingConvention || a->variadic != b->variadic ||
                        a->parameters.size() != b->parameters.size())
                    {
                        return false;
                    }
                    const auto same = [](const auto& left, const auto& right)
                    {
                        return left.token == right.token && left.pointerDepth == right.pointerDepth &&
                               left.pointeeConst == right.pointeeConst;
                    };
                    if (!same(a->result, b->result))
                    {
                        return false;
                    }
                    for (std::size_t i = 0; i < a->parameters.size(); ++i)
                    {
                        if (!same(a->parameters[i], b->parameters[i]))
                        {
                            return false;
                        }
                    }
                    return true;
                };
                // EN: The same C function-pointer typedef in a live project and in a precompiled one, whose record
                //     parameters or result are the live records already reconciled with the precompiled ones.
                // ES: El mismo typedef C de puntero a funcion en un proyecto vivo y en uno precompilado, cuyos records
                //     de parametros o resultado son records vivos ya conciliados con los precompilados.
                const auto reconciledFunctionRecordAlias = [&]()
                {
                    if (!selected || selected->projectOrdinal == alias.projectOrdinal ||
                        !selected->declaration.clangUsr || !alias.declaration.clangUsr ||
                        selected->declaration.clangUsr->empty() ||
                        *selected->declaration.clangUsr != *alias.declaration.clangUsr ||
                        selected->declaration.underlyingType.canonicalSpelling !=
                            alias.declaration.underlyingType.canonicalSpelling)
                    {
                        return false;
                    }
                    const auto& root = alias.declaration.underlyingType;
                    if (root.kind != interop::CppTypeKind::Pointer || !root.element ||
                        root.element->kind != interop::CppTypeKind::Function)
                    {
                        return false;
                    }
                    std::vector<const interop::CppType*> pending{&root};
                    std::size_t records = 0;
                    while (!pending.empty())
                    {
                        const interop::CppType* type = pending.back();
                        pending.pop_back();
                        if (!type || pending.size() > 256)
                        {
                            return false;
                        }
                        if (type->kind == interop::CppTypeKind::Record)
                        {
                            if (!type->recordIdentity || !type->recordIdentity->clangUsr ||
                                type->recordIdentity->clangUsr->empty())
                            {
                                return false;
                            }
                            const auto& usr = type->recordIdentity->clangUsr;
                            const auto left = canonicalCType(selected->projectOrdinal, {}, usr);
                            const auto right = canonicalCType(alias.projectOrdinal, {}, usr);
                            if (!left || !right || *left != *right)
                            {
                                return false;
                            }
                            ++records;
                            continue;
                        }
                        if (type->element)
                        {
                            pending.push_back(type->element.get());
                        }
                        if (type->function)
                        {
                            pending.push_back(&type->function->returnType);
                            for (const auto& parameter : type->function->parameterTypes)
                            {
                                pending.push_back(&parameter);
                            }
                        }
                    }
                    return records != 0;
                };
                // Same C file-scope typedef of a builtin scalar (or pointer to one) in two projects: the canonical
                // spelling compared below is its whole identity; Clang's USR differs only in the header's name.
                // Mismo typedef C de ámbito de archivo de un escalar predefinido (o puntero a él) en dos proyectos:
                // el tipo canónico comparado abajo es toda su identidad; el USR solo difiere en el encabezado.
                const auto compatibleScalarAlias = [&]()
                {
                    if (!selected || qualified != alias.declaration.name ||
                        selected->declaration.name != alias.declaration.name || !selected->declaration.clangUsr ||
                        !alias.declaration.clangUsr)
                    {
                        return false;
                    }
                    if (!cppAliasBuiltinType(selected->declaration.underlyingType) ||
                        !cppAliasBuiltinType(alias.declaration.underlyingType))
                    {
                        return false;
                    }
                    const std::string suffix = "@T@" + alias.declaration.name;
                    const auto fileTypedef = [&](const std::string& value)
                    {
                        return value.size() > suffix.size() + 2 && value.compare(0, 2, "c:") == 0 &&
                               value.compare(value.size() - suffix.size(), suffix.size(), suffix) == 0;
                    };
                    return *selected->declaration.clangUsr == *alias.declaration.clangUsr ||
                           (fileTypedef(*selected->declaration.clangUsr) && fileTypedef(*alias.declaration.clangUsr));
                };
                // EN: T08-015-03c. The same C typedef of a record from the same header in two live projects of a
                //     graph, one of them the owner (each imports the header with its own reference): the owner's
                //     alias names the owner's record. Homonymous typedefs of other records stay ambiguous.
                // ES: T08-015-03c. El mismo typedef C de un record del mismo encabezado en dos proyectos vivos de un
                //     grafo, uno de ellos el duenio (cada uno importa el encabezado con su referencia): el alias del
                //     duenio nombra el record del duenio. Los typedef homonimos de otros records siguen ambiguos.
                const auto sameLiveRecordAlias = [&]()
                {
                    if (!selected || selected->projectOrdinal == alias.projectOrdinal ||
                        (selected->projectOrdinal != owner && alias.projectOrdinal != owner) ||
                        selected->fromPrecompiledCatalog || alias.fromPrecompiledCatalog ||
                        !selected->declaration.clangUsr || selected->declaration.clangUsr->empty() ||
                        selected->declaration.clangUsr != alias.declaration.clangUsr ||
                        selected->declaration.underlyingType.canonicalSpelling !=
                            alias.declaration.underlyingType.canonicalSpelling)
                    {
                        return false;
                    }
                    const auto a = cppAliasRecordType(selected->declaration.underlyingType);
                    const auto b = cppAliasRecordType(alias.declaration.underlyingType);
                    return a && b && a->canonicalName == b->canonicalName && a->clangUsr && !a->clangUsr->empty() &&
                           a->clangUsr == b->clangUsr && a->pointerDepth == b->pointerDepth &&
                           a->pointeeConst == b->pointeeConst;
                };
                if (selected && (selectedName != qualified ||
                                 (selected->projectOrdinal != alias.projectOrdinal && !reconciledRecordAlias() &&
                                  !compatibleFunctionAlias() && !compatibleScalarAlias() &&
                                  !reconciledFunctionRecordAlias() && !sameLiveRecordAlias()) ||
                                 selected->targetTriple != alias.targetTriple ||
                                 selected->declaration.underlyingType.canonicalSpelling !=
                                     alias.declaration.underlyingType.canonicalSpelling))
                {
                    return report(diagnostics::DiagnosticId::AmbiguousTypeName,
                                  "conflicting C/C++ type alias '" + syntax->baseName() + "'" + " (projects " +
                                      std::to_string(selected->projectOrdinal) + "," +
                                      std::to_string(alias.projectOrdinal) + "; types '" +
                                      selected->declaration.underlyingType.canonicalSpelling + "','" +
                                      alias.declaration.underlyingType.canonicalSpelling + "'; USRs '" +
                                      selected->declaration.clangUsr.value_or("<none>") + "','" +
                                      alias.declaration.clangUsr.value_or("<none>") + "'; reconciled=" +
                                      (reconciledRecordAlias() ? "yes" : "no") + ")" + reconciliationDetails());
                }
                const auto& usr = alias.declaration.clangUsr;
                const auto recordIdentity = cppAliasRecordType(alias.declaration.underlyingType);
                const auto enumIdentity = cppAliasEnumType(alias.declaration.underlyingType);
                if (usr && !usr->empty())
                {
                    if (knownAliasUsr && *knownAliasUsr != *usr)
                    {
                        // Clang's file-scope C typedef USR includes the header's
                        // basename, which is not part of the C type identity.
                        const std::string suffix = "@T@" + alias.declaration.name;
                        const auto isFileTypedef = [&](const std::string& value)
                        {
                            return value.size() > suffix.size() + 2 && value.compare(0, 2, "c:") == 0 &&
                                   value.compare(value.size() - suffix.size(), suffix.size(), suffix) == 0;
                        };
                        const auto compatible = [](const auto& left, const auto& right)
                        {
                            return !left || left->empty() || !right || right->empty() || left == right;
                        };
                        // EN: L-018. A C++ typedef in a namespace may be redeclared in several headers (GLM declares
                        //     `typedef mat<4, 4, float, defaultp> mat4;` in fwd.hpp and in matrix_float4x4.hpp); the
                        //     redeclarations are one typedef-name ([dcl.typedef]), but each session may keep a
                        //     different one, whose USR differs only in the header's basename
                        //     (`c:fwd.hpp@N@glm@T@mat4`). The USRs without that file part must be equal; the aliased
                        //     type was already compared.
                        // ES: L-018. Un typedef C++ en un namespace puede redeclararse en varios encabezados (GLM
                        // declara
                        //     `typedef mat<4, 4, float, defaultp> mat4;` en fwd.hpp y en matrix_float4x4.hpp); las
                        //     redeclaraciones son un solo typedef-name ([dcl.typedef]), pero cada sesion puede
                        //     conservar una distinta, cuyo USR solo difiere en el nombre base del encabezado. Los USR
                        //     sin esa parte de archivo deben ser iguales; el tipo con alias ya se comparo.
                        const auto withoutFile = [](const std::string& value)
                        {
                            const auto at = value.find('@');
                            return at == std::string::npos ? value : value.substr(at);
                        };
                        if ((qualified != alias.declaration.name && withoutFile(*knownAliasUsr) != withoutFile(*usr)) ||
                            conflictingRecordUsr || conflictingEnumUsr || !isFileTypedef(*knownAliasUsr) ||
                            !isFileTypedef(*usr) ||
                            !compatible(knownRecordUsr, recordIdentity ? recordIdentity->clangUsr : std::nullopt) ||
                            !compatible(knownEnumUsr, enumIdentity ? enumIdentity->clangUsr : std::nullopt))
                        {
                            return report(diagnostics::DiagnosticId::AmbiguousTypeName,
                                          "conflicting C/C++ type alias '" + syntax->baseName() + "'");
                        }
                    }
                    knownAliasUsr = usr;
                }
                if (recordIdentity && recordIdentity->clangUsr && !recordIdentity->clangUsr->empty())
                {
                    if (knownRecordUsr && knownRecordUsr != recordIdentity->clangUsr)
                    {
                        conflictingRecordUsr = true;
                    }
                    else
                    {
                        knownRecordUsr = recordIdentity->clangUsr;
                    }
                }
                if (enumIdentity && enumIdentity->clangUsr && !enumIdentity->clangUsr->empty())
                {
                    if (knownEnumUsr && knownEnumUsr != enumIdentity->clangUsr)
                    {
                        conflictingEnumUsr = true;
                    }
                    else
                    {
                        knownEnumUsr = enumIdentity->clangUsr;
                    }
                }
                // Keep the current producer's spelling when equivalent aliases
                // from several precompiled modules are visible in its template.
                if (!selected || selected->projectOrdinal != owner || alias.projectOrdinal == owner)
                {
                    selected = &alias;
                    selectedName = qualified;
                }
            }
        }
        // EN: T08-D10: in the producer's catalogue, the C records imported by other libraries (for example the
        //     homonymous anonymous struct named by the other producer's typedef) are not candidates either.
        // ES: T08-D10: en el catalogo del productor, los records C importados por otras bibliotecas (por ejemplo el
        //     struct anonimo homonimo que nombra el typedef del otro productor) tampoco son candidatos.
        if (ownerCatalogOnly)
        {
            std::erase_if(nativeCandidates,
                          [&](const auto ordinal)
                          {
                              const auto* declaration = typeForOrdinal(ordinal);
                              if (!declaration || declaration->projectOrdinal == owner)
                              {
                                  return false;
                              }
                              const auto found = cppImportedTypesByIdentityKey_.find(declaration->identity.key());
                              if (found == cppImportedTypesByIdentityKey_.end())
                              {
                                  return false;
                              }
                              return std::any_of(found->second.begin(), found->second.end(),
                                                 [&](const std::size_t idx)
                                                 {
                                                     return cppImportedTypes_[idx].projectOrdinal ==
                                                            declaration->projectOrdinal;
                                                 });
                          });
        }
        if (!selected)
        {
            if (!nativeCandidates.empty())
            {
                return true;
            }
            continue;
        }
        expandedAlias = selected;
        const auto& originalAlias = selected->declaration.underlyingType;
        const bool volatileAliasPointee = originalAlias.kind == interop::CppTypeKind::Pointer &&
                                          originalAlias.element && originalAlias.element->isVolatile &&
                                          (originalAlias.element->kind == interop::CppTypeKind::Record ||
                                           originalAlias.element->kind == interop::CppTypeKind::Enumeration);
        interop::CppType normalizedAlias = originalAlias;
        if (volatileAliasPointee)
        {
            auto element = std::make_shared<interop::CppType>(*originalAlias.element);
            element->isVolatile = false;
            normalizedAlias.element = std::move(element);
        }
        const auto record = cppAliasRecordType(normalizedAlias);
        const auto enumeration = cppAliasEnumType(normalizedAlias);
        const auto compatibleUsr = [](const auto& left, const auto& right)
        {
            return !left || !right || left == right;
        };
        // EN: T08-015-03c. A live project of the graph whose own reference declares the owner's typedef.
        // ES: T08-015-03c. Un proyecto vivo del grafo cuya propia referencia declara el typedef del duenio.
        const auto sameLiveAliasIn = [&](std::size_t projectOrdinal)
        {
            if (selected->fromPrecompiledCatalog || !selected->declaration.clangUsr ||
                selected->declaration.clangUsr->empty())
            {
                return false;
            }
            const auto found = cppAliasesByUsr_.find(*selected->declaration.clangUsr);
            if (found == cppAliasesByUsr_.end())
            {
                return false;
            }
            return std::any_of(found->second.begin(), found->second.end(),
                               [&](const std::size_t idx)
                               {
                                   const auto& other = cppImportedTypeAliases_[idx];
                                   return other.projectOrdinal == projectOrdinal && !other.fromPrecompiledCatalog &&
                                          other.declaration.underlyingType.canonicalSpelling ==
                                              selected->declaration.underlyingType.canonicalSpelling;
                               });
        };
        // EN: C5-06. C keeps tags apart from ordinary names: with `enum mode` and `typedef int mode` the name `mode`
        //     written as a type is the typedef, as in C. When every other type of that name is a C tag of the same
        //     project (an imported enum, struct or union that is not the alias's own target), the typedef wins; the
        //     tag stays reachable by its identity (the signatures that name `enum mode`).
        // ES: C5-06. C separa las etiquetas de los nombres ordinarios: con `enum mode` y `typedef int mode`, el nombre
        //     `mode` escrito como tipo es el typedef, como en C. Si todos los otros tipos de ese nombre son etiquetas C
        //     del mismo proyecto (y no el destino del propio alias), gana el typedef.
        const bool cOrdinaryName =
            !nativeCandidates.empty() && !record && !enumeration &&
            std::all_of(nativeCandidates.begin(), nativeCandidates.end(),
                        [&](const auto candidate)
                        {
                            const auto* declaration = typeForOrdinal(candidate);
                            if (!declaration)
                            {
                                return false;
                            }
                            const std::string key = declaration->identity.key();
                            auto matchesCTag = [&](const std::vector<std::size_t>& bucket)
                            {
                                return std::any_of(bucket.begin(), bucket.end(),
                                                   [&](const std::size_t idx)
                                                   {
                                                       const auto& imported = cppImportedTypes_[idx];
                                                       return imported.projectOrdinal == selected->projectOrdinal &&
                                                              (imported.origin == CppImportedTypeOrigin::CEnum ||
                                                               imported.origin == CppImportedTypeOrigin::CStruct ||
                                                               imported.origin == CppImportedTypeOrigin::CUnion);
                                                   });
                            };
                            if (const auto byKey = cppImportedTypesByIdentityKey_.find(key);
                                byKey != cppImportedTypesByIdentityKey_.end() && matchesCTag(byKey->second))
                            {
                                return true;
                            }
                            if (const auto byRec = cppImportedTypesByReconciledKey_.find(key);
                                byRec != cppImportedTypesByReconciledKey_.end() && matchesCTag(byRec->second))
                            {
                                return true;
                            }
                            return false;
                        });
        if (!nativeCandidates.empty() && !cOrdinaryName)
        {
            if (record && record->pointerDepth == 0 && !record->pointeeConst && selected->projectOrdinal == owner &&
                (!selected->equivalentRecordFunctionAliases.empty() ||
                 (!selected->fromPrecompiledCatalog && nativeCandidates.size() > 1)))
            {
                bool ownerFound = false;
                bool allEquivalentImports = true;
                for (const auto candidate : nativeCandidates)
                {
                    const auto* declaration = typeForOrdinal(candidate);
                    if (!declaration || declaration->identity.fullyQualifiedName() != record->canonicalName ||
                        declaration->parts.size() != 1 || declaration->parts.front().syntax)
                    {
                        allEquivalentImports = false;
                        break;
                    }
                    bool matchingImport = false;
                    if (const auto byKey = cppImportedTypesByIdentityKey_.find(declaration->identity.key());
                        byKey != cppImportedTypesByIdentityKey_.end())
                    {
                        matchingImport =
                            std::any_of(byKey->second.begin(), byKey->second.end(),
                                        [&](const std::size_t idx)
                                        {
                                            const auto& imported = cppImportedTypes_[idx];
                                            return imported.projectOrdinal == declaration->projectOrdinal &&
                                                   imported.sourcePath == declaration->parts.front().sourcePath &&
                                                   compatibleUsr(record->clangUsr, imported.clangUsr);
                                        });
                    }
                    if (!matchingImport)
                    {
                        allEquivalentImports = false;
                        break;
                    }
                    if (declaration->projectOrdinal == owner)
                    {
                        ownerFound = true;
                    }
                    else if (std::none_of(selected->equivalentRecordFunctionAliases.begin(),
                                          selected->equivalentRecordFunctionAliases.end(),
                                          [&](const auto& item)
                                          {
                                              return item.first == declaration->projectOrdinal;
                                          }) &&
                             !sameLiveAliasIn(declaration->projectOrdinal))
                    {
                        allEquivalentImports = false;
                        break;
                    }
                }
                if (ownerFound && allEquivalentImports)
                {
                    const_cast<ast::TypeSyntax*>(syntax)->setOriginProjectOrdinal(owner);
                    return true;
                }
            }
            if (record && record->pointerDepth == 0 && !record->pointeeConst && nativeCandidates.size() == 1)
            {
                const auto* canonical = typeForOrdinal(nativeCandidates.front());
                if (canonical)
                {
                    if (const auto byRec = cppImportedTypesByReconciledKey_.find(canonical->identity.key());
                        byRec != cppImportedTypesByReconciledKey_.end())
                    {
                        for (const std::size_t idx : byRec->second)
                        {
                            const auto& imported = cppImportedTypes_[idx];
                            if (imported.projectOrdinal == selected->projectOrdinal &&
                                imported.identity.fullyQualifiedName() == record->canonicalName &&
                                compatibleUsr(record->clangUsr, imported.clangUsr))
                            {
                                return true;
                            }
                        }
                    }
                }
            }
            if (record && record->pointerDepth == 0 && !record->pointeeConst && nativeCandidates.size() == 1)
            {
                // Imported ordinal indices are finalized after binding. Inspect the already
                // aggregated declaration and its originating input instead of that later index.
                const auto* declaration = typeForOrdinal(nativeCandidates.front());
                if (declaration && declaration->projectOrdinal == selected->projectOrdinal &&
                    declaration->identity.fullyQualifiedName() == record->canonicalName &&
                    declaration->parts.size() == 1 && !declaration->parts.front().syntax)
                {
                    if (const auto byKey = cppImportedTypesByIdentityKey_.find(declaration->identity.key());
                        byKey != cppImportedTypesByIdentityKey_.end())
                    {
                        for (const std::size_t idx : byKey->second)
                        {
                            const auto& imported = cppImportedTypes_[idx];
                            if (imported.projectOrdinal == selected->projectOrdinal &&
                                compatibleUsr(record->clangUsr, imported.clangUsr) &&
                                imported.sourcePath == declaration->parts.front().sourcePath)
                            {
                                return true;
                            }
                        }
                    }
                }
            }
            if (enumeration && enumeration->pointerDepth == 0 && !enumeration->pointeeConst &&
                nativeCandidates.size() == 1)
            {
                const auto* canonical = typeForOrdinal(nativeCandidates.front());
                if (canonical)
                {
                    if (const auto byRec = cppImportedTypesByReconciledKey_.find(canonical->identity.key());
                        byRec != cppImportedTypesByReconciledKey_.end())
                    {
                        for (const std::size_t idx : byRec->second)
                        {
                            const auto& imported = cppImportedTypes_[idx];
                            if (imported.projectOrdinal == selected->projectOrdinal && imported.enumBase &&
                                imported.identity.fullyQualifiedName() == enumeration->name &&
                                compatibleUsr(enumeration->clangUsr, imported.clangUsr) &&
                                imported.enumBase->token == enumeration->base.token)
                            {
                                return true;
                            }
                        }
                    }
                }
                const auto* declaration = typeForOrdinal(nativeCandidates.front());
                if (declaration && declaration->projectOrdinal == selected->projectOrdinal &&
                    declaration->identity.fullyQualifiedName() == enumeration->name && declaration->parts.size() == 1)
                {
                    if (const auto byKey = cppImportedTypesByIdentityKey_.find(declaration->identity.key());
                        byKey != cppImportedTypesByIdentityKey_.end())
                    {
                        for (const std::size_t idx : byKey->second)
                        {
                            const auto& imported = cppImportedTypes_[idx];
                            if (imported.projectOrdinal == selected->projectOrdinal && imported.enumBase &&
                                compatibleUsr(enumeration->clangUsr, imported.clangUsr) &&
                                imported.sourcePath == declaration->parts.front().sourcePath &&
                                imported.enumBase->token == enumeration->base.token)
                            {
                                return true;
                            }
                        }
                    }
                }
            }
            return report(diagnostics::DiagnosticId::AmbiguousTypeName,
                          "C/C++ type alias conflicts with a native type '" + syntax->baseName() + "'");
        }
        if (enumeration && selected->targetTriple == "x86_64-pc-windows-msvc")
        {
            const CppImportedTypeDeclaration* target = nullptr;
            if (const auto byFqn = cppImportedTypesByFqn_.find(enumeration->name);
                byFqn != cppImportedTypesByFqn_.end())
            {
                for (const std::size_t idx : byFqn->second)
                {
                    const auto& imported = cppImportedTypes_[idx];
                    if (imported.projectOrdinal == selected->projectOrdinal && imported.enumBase &&
                        compatibleUsr(enumeration->clangUsr, imported.clangUsr) &&
                        imported.enumBase->token == enumeration->base.token)
                    {
                        if (target)
                        {
                            return report(diagnostics::DiagnosticId::AmbiguousTypeName,
                                          "ambiguous imported enum for alias '" + syntax->baseName() + "'");
                        }
                        target = &imported;
                    }
                }
            }
            if (!target ||
                (volatileAliasPointee &&
                 (!syntax->modifiers().empty() || syntax->isPointeeConst() || syntax->isPointeeVolatile())) ||
                (enumeration->pointeeConst && !syntax->modifiers().empty()) ||
                ((syntax->isPointeeConst() || syntax->isPointeeVolatile()) && enumeration->pointerDepth != 0))
            {
                return report(diagnostics::DiagnosticId::InvalidUsingTarget,
                              "C/C++ enum alias cannot yet be resolved safely: '" + syntax->baseName() + "'");
            }
            auto* mutableSyntax = const_cast<ast::TypeSyntax*>(syntax);
            mutableSyntax->setBaseTokenKind(lexer::TokenKind::Identifier);
            mutableSyntax->setBaseName(enumeration->name);
            mutableSyntax->setOriginProjectOrdinal(selected->projectOrdinal);
            mutableSyntax->setOriginNamespace("");
            mutableSyntax->prependModifiers(cppPointerModifiers(selected->declaration.underlyingType));
            mutableSyntax->setPointeeConst(mutableSyntax->isPointeeConst() || enumeration->pointeeConst);
            mutableSyntax->setPointeeVolatile(mutableSyntax->isPointeeVolatile() || volatileAliasPointee);
            return true;
        }
        if (record && selected->targetTriple == "x86_64-pc-windows-msvc")
        {
            const CppImportedTypeDeclaration* target = nullptr;
            if (const auto byFqn = cppImportedTypesByFqn_.find(record->canonicalName);
                byFqn != cppImportedTypesByFqn_.end())
            {
                for (const std::size_t idx : byFqn->second)
                {
                    const auto& imported = cppImportedTypes_[idx];
                    if (imported.projectOrdinal == selected->projectOrdinal &&
                        compatibleUsr(record->clangUsr, imported.clangUsr))
                    {
                        if (target)
                        {
                            return report(diagnostics::DiagnosticId::AmbiguousTypeName,
                                          "ambiguous imported record for alias '" + syntax->baseName() + "'");
                        }
                        target = &imported;
                    }
                }
            }
            if (!target ||
                (volatileAliasPointee &&
                 (!syntax->modifiers().empty() || syntax->isPointeeConst() || syntax->isPointeeVolatile())) ||
                (record->pointeeConst && !syntax->modifiers().empty()) ||
                ((syntax->isPointeeConst() || syntax->isPointeeVolatile()) && record->pointerDepth != 0))
            {
                return report(diagnostics::DiagnosticId::InvalidUsingTarget,
                              "C/C++ record alias cannot yet be resolved safely: '" + syntax->baseName() + "'");
            }
            auto* mutableSyntax = const_cast<ast::TypeSyntax*>(syntax);
            mutableSyntax->setBaseTokenKind(lexer::TokenKind::Identifier);
            mutableSyntax->setBaseName(record->name);
            mutableSyntax->setOriginProjectOrdinal(selected->projectOrdinal);
            mutableSyntax->setOriginNamespace("");
            mutableSyntax->prependModifiers(cppPointerModifiers(selected->declaration.underlyingType));
            mutableSyntax->setPointeeConst(mutableSyntax->isPointeeConst() || record->pointeeConst);
            mutableSyntax->setPointeeVolatile(mutableSyntax->isPointeeVolatile() || volatileAliasPointee);
            return true;
        }
        const auto& incompleteArray = selected->declaration.underlyingType;
        if (selected->targetTriple == "x86_64-pc-windows-msvc" && incompleteArray.kind == interop::CppTypeKind::Array &&
            incompleteArray.isIncompleteArray)
        {
            const interop::CppType* element = &incompleteArray;
            std::vector<std::optional<std::uint64_t>> dimensions;
            while (element && element->kind == interop::CppTypeKind::Array)
            {
                if (element->isConst || element->isVolatile || !element->element ||
                    (!element->isIncompleteArray && (!element->arrayCount || *element->arrayCount == 0)) ||
                    (element->isIncompleteArray && !dimensions.empty()))
                {
                    return report(diagnostics::DiagnosticId::InvalidUsingTarget,
                                  "C incomplete array alias has an unsupported bound or qualifier");
                }
                dimensions.push_back(element->isIncompleteArray ? std::nullopt : element->arrayCount);
                element = element->element.get();
            }
            const auto builtin = element ? cppAliasBuiltinType(*element) : std::nullopt;
            const auto enumeration = element ? cppAliasEnumType(*element) : std::nullopt;
            const auto record = element ? cppAliasRecordType(*element) : std::nullopt;
            if ((!builtin && !enumeration && !record) || syntax->isPointeeConst() ||
                (builtin && builtin->pointeeConst) || (enumeration && enumeration->pointeeConst) ||
                (record && record->pointeeConst))
            {
                return report(diagnostics::DiagnosticId::InvalidUsingTarget,
                              "C incomplete array element cannot be represented safely");
            }
            const std::string name = builtin       ? std::string(builtin->name)
                                     : enumeration ? enumeration->name
                                                   : record->name;
            if (!builtin)
            {
                const std::string identity = enumeration ? enumeration->name : record->canonicalName;
                bool foundElement = false;
                if (const auto byFqn = cppImportedTypesByFqn_.find(identity); byFqn != cppImportedTypesByFqn_.end())
                {
                    foundElement = std::any_of(
                        byFqn->second.begin(), byFqn->second.end(),
                        [&](const std::size_t idx)
                        {
                            const auto& item = cppImportedTypes_[idx];
                            return item.projectOrdinal == selected->projectOrdinal &&
                                   compatibleUsr(enumeration ? enumeration->clangUsr : record->clangUsr,
                                                 item.clangUsr) &&
                                   item.deferredImportError.empty() &&
                                   (enumeration ? item.enumBase && item.enumBase->token == enumeration->base.token
                                                : item.kind == NamedTypeDeclarationKind::Struct);
                        });
                }
                if (!foundElement)
                {
                    return report(diagnostics::DiagnosticId::InvalidUsingTarget,
                                  "C incomplete array element type is unavailable");
                }
            }
            auto& arena = const_cast<ProjectSyntaxUnit&>(unit).arena();
            auto modifiers = cppPointerModifiers(*element);
            for (auto dimension = dimensions.rbegin(); dimension != dimensions.rend(); ++dimension)
            {
                ast::TypeModifierSyntax modifier;
                modifier.range = syntax->range();
                if (!*dimension)
                {
                    modifier.kind = ast::TypeModifierSyntaxKind::IncompleteArray;
                }
                else
                {
                    auto* count = arena.make<ast::AstNode>(ast::AstNodeKind::IntegerLiteralExpression, syntax->range());
                    count->setTokenKind(lexer::TokenKind::IntegerLiteral);
                    count->setText(std::to_string(**dimension));
                    count->setIntegerValue(**dimension);
                    modifier.kind = ast::TypeModifierSyntaxKind::Array;
                    modifier.arrayCount = count;
                }
                modifiers.push_back(modifier);
            }
            auto* mutableSyntax = const_cast<ast::TypeSyntax*>(syntax);
            mutableSyntax->setBaseTokenKind(builtin ? builtin->token : lexer::TokenKind::Identifier);
            mutableSyntax->setBaseName(name);
            if (!builtin)
            {
                mutableSyntax->setOriginProjectOrdinal(selected->projectOrdinal);
                mutableSyntax->setOriginNamespace("");
            }
            mutableSyntax->prependModifiers(modifiers);
            return true;
        }
        const auto array = cppAliasArrayType(selected->declaration.underlyingType);
        if (array && selected->targetTriple == "x86_64-pc-windows-msvc")
        {
            if ((array->element.pointeeConst && !syntax->modifiers().empty()) ||
                (syntax->isPointeeConst() && array->element.pointerDepth != 0))
            {
                return report(diagnostics::DiagnosticId::InvalidUsingTarget,
                              "C/C++ array alias has qualifiers that cannot yet be represented: '" +
                                  syntax->baseName() + "'");
            }
            auto* mutableSyntax = const_cast<ast::TypeSyntax*>(syntax);
            auto& arena = const_cast<ProjectSyntaxUnit&>(unit).arena();
            std::vector<ast::TypeModifierSyntax> modifiers = cppPointerModifiers(selected->declaration.underlyingType);
            for (auto dimension = array->dimensions.rbegin(); dimension != array->dimensions.rend(); ++dimension)
            {
                auto* count = arena.make<ast::AstNode>(ast::AstNodeKind::IntegerLiteralExpression, syntax->range());
                count->setTokenKind(lexer::TokenKind::IntegerLiteral);
                count->setText(std::to_string(*dimension));
                count->setIntegerValue(*dimension);
                ast::TypeModifierSyntax modifier;
                modifier.kind = ast::TypeModifierSyntaxKind::Array;
                modifier.arrayCount = count;
                modifier.range = syntax->range();
                modifiers.push_back(modifier);
            }
            mutableSyntax->setBaseTokenKind(array->element.token);
            mutableSyntax->setBaseName(std::string(array->element.name));
            mutableSyntax->prependModifiers(modifiers);
            mutableSyntax->setPointeeConst(mutableSyntax->isPointeeConst() || array->element.pointeeConst);
            return true;
        }
        const auto& arrayUnderlying = selected->declaration.underlyingType;
        if (arrayUnderlying.kind == interop::CppTypeKind::Array && selected->targetTriple == "x86_64-pc-windows-msvc")
        {
            const interop::CppType* element = &arrayUnderlying;
            std::vector<std::uint64_t> dimensions;
            while (element && element->kind == interop::CppTypeKind::Array)
            {
                if (element->isConst || element->isVolatile || !element->arrayCount || *element->arrayCount == 0 ||
                    !element->element)
                {
                    return report(diagnostics::DiagnosticId::InvalidUsingTarget,
                                  "C array alias has an unsupported bound or qualifier");
                }
                dimensions.push_back(*element->arrayCount);
                element = element->element.get();
            }
            const auto enumElement = element ? cppAliasEnumType(*element) : std::nullopt;
            const auto recordElement = element ? cppAliasRecordType(*element) : std::nullopt;
            const std::string name = enumElement     ? enumElement->name
                                     : recordElement ? recordElement->name
                                                     : std::string{};
            const std::string identity = enumElement     ? enumElement->name
                                         : recordElement ? recordElement->canonicalName
                                                         : std::string{};
            if (name.empty() || (enumElement ? enumElement->pointeeConst : recordElement->pointeeConst) ||
                syntax->isPointeeConst())
            {
                return report(diagnostics::DiagnosticId::InvalidUsingTarget,
                              "C array alias element cannot be represented safely");
            }
            bool foundElement = false;
            if (const auto byFqn = cppImportedTypesByFqn_.find(identity); byFqn != cppImportedTypesByFqn_.end())
            {
                foundElement = std::any_of(
                    byFqn->second.begin(), byFqn->second.end(),
                    [&](const std::size_t idx)
                    {
                        const auto& item = cppImportedTypes_[idx];
                        return item.projectOrdinal == selected->projectOrdinal &&
                               compatibleUsr(enumElement ? enumElement->clangUsr : recordElement->clangUsr,
                                             item.clangUsr) &&
                               item.deferredImportError.empty() &&
                               (enumElement ? item.enumBase && item.enumBase->token == enumElement->base.token
                                            : item.kind == NamedTypeDeclarationKind::Struct);
                    });
            }
            if (!foundElement)
            {
                return report(diagnostics::DiagnosticId::InvalidUsingTarget,
                              "C array alias element type is unavailable");
            }
            auto& arena = const_cast<ProjectSyntaxUnit&>(unit).arena();
            std::vector<ast::TypeModifierSyntax> modifiers = cppPointerModifiers(arrayUnderlying);
            for (auto dimension = dimensions.rbegin(); dimension != dimensions.rend(); ++dimension)
            {
                auto* count = arena.make<ast::AstNode>(ast::AstNodeKind::IntegerLiteralExpression, syntax->range());
                count->setTokenKind(lexer::TokenKind::IntegerLiteral);
                count->setText(std::to_string(*dimension));
                count->setIntegerValue(*dimension);
                ast::TypeModifierSyntax modifier;
                modifier.kind = ast::TypeModifierSyntaxKind::Array;
                modifier.arrayCount = count;
                modifier.range = syntax->range();
                modifiers.push_back(modifier);
            }
            auto* mutableSyntax = const_cast<ast::TypeSyntax*>(syntax);
            mutableSyntax->setBaseTokenKind(lexer::TokenKind::Identifier);
            mutableSyntax->setBaseName(name);
            mutableSyntax->setOriginProjectOrdinal(selected->projectOrdinal);
            mutableSyntax->setOriginNamespace("");
            mutableSyntax->prependModifiers(modifiers);
            return true;
        }
        // FA1: an alias of a function type (`typedef float F(int, void*);`) names the function itself, not a pointer
        //     to it: its uses write the pointer (`F* p`, `F*[4] table`). The pointer written next to the alias name
        //     and the alias together are the function pointer an alias of a pointer to that function type names, with
        //     the same signature, parameter and result types and calling convention; the remaining use-site
        //     modifiers apply to that pointer. A use without that pointer names a function, which is not an object.
        const auto& declaredUnderlying = selected->declaration.underlyingType;
        const bool functionTypeAlias =
            declaredUnderlying.kind == interop::CppTypeKind::Function && declaredUnderlying.function != nullptr;
        if (functionTypeAlias &&
            (syntax->modifiers().empty() || syntax->modifiers().front().kind != ast::TypeModifierSyntaxKind::Pointer))
        {
            return report(diagnostics::DiagnosticId::InvalidUsingTarget,
                          "C function type alias '" + syntax->baseName() +
                              "' names a function, not an object; write '" + syntax->baseName() +
                              "*' for a pointer to it");
        }
        interop::CppType functionPointer;
        if (functionTypeAlias)
        {
            functionPointer.kind = interop::CppTypeKind::Pointer;
            functionPointer.sizeBits = 64;
            functionPointer.alignmentBits = 64;
            functionPointer.element = std::make_shared<interop::CppType>(declaredUnderlying);
        }
        const interop::CppType& callbackAliasType = functionTypeAlias ? functionPointer : declaredUnderlying;
        // FA1: a callback alias takes pointers and fixed arrays at its use (`Callback*`, `Callback[4]`).
        const bool callbackModifiersSupported = std::all_of(
            syntax->modifiers().begin() + (functionTypeAlias ? 1 : 0), syntax->modifiers().end(),
            [](const auto& modifier)
            {
                return modifier.kind == ast::TypeModifierSyntaxKind::Pointer ||
                       (modifier.kind == ast::TypeModifierSyntaxKind::Array && modifier.arrayCount != nullptr);
            });
        const auto function = cppAliasFunctionType(callbackAliasType);
        if (function && selected->targetTriple == "x86_64-pc-windows-msvc")
        {
            if (syntax->isPointeeConst() || !callbackModifiersSupported)
            {
                return report(diagnostics::DiagnosticId::InvalidUsingTarget,
                              "C function pointer alias has unsupported use-site modifiers: '" + syntax->baseName() +
                                  "'");
            }
            auto& arena = const_cast<ProjectSyntaxUnit&>(unit).arena();
            const auto& original = *callbackAliasType.element->function;
            const auto makeType = [&](const CppAliasBuiltinType& type, const interop::CppType& source)
            {
                auto* result = arena.make<ast::TypeSyntax>(syntax->range(), type.token, std::string(type.name));
                result->prependModifiers(cppPointerModifiers(source));
                result->setPointeeConst(type.pointeeConst);
                // C3-02: a narrow `_BitInt(N)` value keeps N. / Un valor `_BitInt(N)` estrecho conserva N.
                if (source.kind != interop::CppTypeKind::Pointer && source.bitIntWidth && source.sizeBits &&
                    *source.bitIntWidth < *source.sizeBits && *source.bitIntWidth < 128U)
                {
                    result->setCppBitIntWidth(static_cast<std::uint8_t>(*source.bitIntWidth));
                }
                return result;
            };
            auto* mutableSyntax = const_cast<ast::TypeSyntax*>(syntax);
            if (functionTypeAlias)
            {
                mutableSyntax->removeFirstModifier(); // FA1
            }
            mutableSyntax->setBaseTokenKind(lexer::TokenKind::Invalid);
            mutableSyntax->setBaseName("$function");
            mutableSyntax->setFunction();
            mutableSyntax->setFunctionCarrier(ast::FunctionTypeCarrierSyntaxKind::Pointer);
            mutableSyntax->setFunctionCallingConvention(function->callingConvention);
            mutableSyntax->setFunctionReturnType(makeType(function->result, original.returnType));
            mutableSyntax->setFunctionVariadic(function->variadic);
            for (std::size_t i = 0; i < function->parameters.size(); ++i)
            {
                mutableSyntax->addTypeArgument(makeType(function->parameters[i], original.parameterTypes[i]));
            }
            return true;
        }
        const auto& underlying = callbackAliasType;
        if (selected->targetTriple == "x86_64-pc-windows-msvc" && underlying.kind == interop::CppTypeKind::Pointer &&
            underlying.sizeBits == 64 && !underlying.isConst && !underlying.isVolatile && underlying.element &&
            underlying.element->kind == interop::CppTypeKind::Function && underlying.element->function &&
            interop::cppFunctionTypeCallable(*underlying.element->function) && !syntax->isPointeeConst() &&
            callbackModifiersSupported)
        {
            const auto& signature = *underlying.element->function;
            auto convention = ast::FunctionCallingConventionSyntaxKind::NativeSharp;
            if (signature.callingConvention == "cdecl")
            {
                convention = ast::FunctionCallingConventionSyntaxKind::C;
            }
            else if (signature.callingConvention == "stdcall")
            {
                convention = ast::FunctionCallingConventionSyntaxKind::StdCall;
            }
            else if (signature.callingConvention == "fastcall")
            {
                convention = ast::FunctionCallingConventionSyntaxKind::FastCall;
            }
            else if (signature.callingConvention == "vectorcall")
            {
                convention = ast::FunctionCallingConventionSyntaxKind::VectorCall;
            }
            else if (signature.callingConvention == "ms_abi")
            {
                convention = ast::FunctionCallingConventionSyntaxKind::Win64;
            }
            else if (signature.callingConvention == "sysv_abi")
            {
                convention = ast::FunctionCallingConventionSyntaxKind::SysV;
            }
            else if (signature.callingConvention == "regcall")
            {
                convention = ast::FunctionCallingConventionSyntaxKind::RegCall;
            }
            else if (signature.callingConvention == "preserve_most")
            {
                convention = ast::FunctionCallingConventionSyntaxKind::PreserveMost;
            }
            else if (signature.callingConvention == "preserve_all")
            {
                convention = ast::FunctionCallingConventionSyntaxKind::PreserveAll;
            }
            else if (signature.callingConvention == "preserve_none")
            {
                convention = ast::FunctionCallingConventionSyntaxKind::PreserveNone;
            }
            // T19-028: the planned C conventions. / Las convenciones C planificadas.
            else if (signature.callingConvention == "swiftcall")
            {
                convention = ast::FunctionCallingConventionSyntaxKind::Swift;
            }
            else if (signature.callingConvention == "swiftasynccall")
            {
                convention = ast::FunctionCallingConventionSyntaxKind::SwiftAsync;
            }
            else if (signature.callingConvention == "intel_ocl_bicc")
            {
                convention = ast::FunctionCallingConventionSyntaxKind::IntelOclBicc;
            }
            else
            {
                return report(diagnostics::DiagnosticId::InvalidUsingTarget,
                              "unsupported C callback calling convention '" + signature.callingConvention +
                                  "' for alias '" + selected->declaration.qualifiedName + "'");
            }
            auto& arena = const_cast<ProjectSyntaxUnit&>(unit).arena();
            const auto makeType = [&](const auto& self, const interop::CppType& type,
                                      std::size_t depth) -> ast::TypeSyntax*
            {
                if (depth >= 64)
                {
                    return nullptr;
                }
                if (type.kind == interop::CppTypeKind::Pointer && type.sizeBits == 64 && !type.isConst &&
                    !type.isVolatile && type.element && type.element->kind == interop::CppTypeKind::Function &&
                    type.element->function && interop::cppFunctionTypeCallable(*type.element->function))
                {
                    const auto& nested = *type.element->function;
                    auto nestedConvention = ast::FunctionCallingConventionSyntaxKind::NativeSharp;
                    if (nested.callingConvention == "cdecl")
                    {
                        nestedConvention = ast::FunctionCallingConventionSyntaxKind::C;
                    }
                    else if (nested.callingConvention == "stdcall")
                    {
                        nestedConvention = ast::FunctionCallingConventionSyntaxKind::StdCall;
                    }
                    else if (nested.callingConvention == "fastcall")
                    {
                        nestedConvention = ast::FunctionCallingConventionSyntaxKind::FastCall;
                    }
                    else if (nested.callingConvention == "vectorcall")
                    {
                        nestedConvention = ast::FunctionCallingConventionSyntaxKind::VectorCall;
                    }
                    else if (nested.callingConvention == "ms_abi")
                    {
                        nestedConvention = ast::FunctionCallingConventionSyntaxKind::Win64;
                    }
                    else if (nested.callingConvention == "sysv_abi")
                    {
                        nestedConvention = ast::FunctionCallingConventionSyntaxKind::SysV;
                    }
                    else if (nested.callingConvention == "regcall")
                    {
                        nestedConvention = ast::FunctionCallingConventionSyntaxKind::RegCall;
                    }
                    else if (nested.callingConvention == "preserve_most")
                    {
                        nestedConvention = ast::FunctionCallingConventionSyntaxKind::PreserveMost;
                    }
                    else if (nested.callingConvention == "preserve_all")
                    {
                        nestedConvention = ast::FunctionCallingConventionSyntaxKind::PreserveAll;
                    }
                    else if (nested.callingConvention == "preserve_none")
                    {
                        nestedConvention = ast::FunctionCallingConventionSyntaxKind::PreserveNone;
                    }
                    else if (nested.callingConvention == "swiftcall")
                    {
                        nestedConvention = ast::FunctionCallingConventionSyntaxKind::Swift;
                    }
                    else if (nested.callingConvention == "swiftasynccall")
                    {
                        nestedConvention = ast::FunctionCallingConventionSyntaxKind::SwiftAsync;
                    }
                    else if (nested.callingConvention == "intel_ocl_bicc")
                    {
                        nestedConvention = ast::FunctionCallingConventionSyntaxKind::IntelOclBicc;
                    }
                    else
                    {
                        return nullptr;
                    }
                    auto* returnType = self(self, nested.returnType, depth + 1);
                    if (!returnType)
                    {
                        return nullptr;
                    }
                    std::vector<ast::TypeSyntax*> arguments;
                    for (const auto& parameter : nested.parameterTypes)
                    {
                        auto* argument = self(self, parameter, depth + 1);
                        if (!argument)
                        {
                            return nullptr;
                        }
                        arguments.push_back(argument);
                    }
                    auto* value = arena.make<ast::TypeSyntax>(syntax->range(), lexer::TokenKind::Invalid, "$function");
                    value->setFunction();
                    value->setFunctionCarrier(ast::FunctionTypeCarrierSyntaxKind::Pointer);
                    value->setFunctionCallingConvention(nestedConvention);
                    value->setFunctionReturnType(returnType);
                    value->setFunctionVariadic(nested.variadic || !nested.hasPrototype); // C3-08
                    for (auto* argument : arguments)
                    {
                        value->addTypeArgument(argument);
                    }
                    return value;
                }
                // EN: T19-001. A pointer to a fixed array of scalars (`double (*)[3]`, the adjusted type of a
                //     parameter `double a[*][3]`) is written `double[3]*`, innermost dimension first, as the
                //     C/C++ mapping keys it. A const or volatile element stays unavailable, as in that mapping.
                // ES: T19-001. Un puntero a un arreglo fijo de escalares (`double (*)[3]`, el tipo ajustado de un
                //     parametro `double a[*][3]`) se escribe `double[3]*`, la dimension interior primero, como lo
                //     clave el mapeo C/C++. Un elemento const o volatile sigue sin estar disponible, como en ese
                //     mapeo.
                if (type.kind == interop::CppTypeKind::Pointer && type.element &&
                    type.element->kind == interop::CppTypeKind::Array && type.sizeBits == 64 && !type.isConst &&
                    !type.isVolatile)
                {
                    std::vector<std::uint64_t> dimensions;
                    const interop::CppType* leaf = type.element.get();
                    while (leaf && leaf->kind == interop::CppTypeKind::Array)
                    {
                        if (!leaf->arrayCount || *leaf->arrayCount == 0 || leaf->isConst || leaf->isVolatile ||
                            dimensions.size() >= 64)
                        {
                            return nullptr;
                        }
                        dimensions.push_back(*leaf->arrayCount);
                        leaf = leaf->element.get();
                    }
                    if (!leaf || leaf->isConst || leaf->isVolatile || leaf->kind == interop::CppTypeKind::Pointer)
                    {
                        return nullptr;
                    }
                    const auto builtin = cppAliasBuiltinType(*leaf);
                    if (!builtin)
                    {
                        return nullptr;
                    }
                    auto* value =
                        arena.make<ast::TypeSyntax>(syntax->range(), builtin->token, std::string(builtin->name));
                    std::vector<ast::TypeModifierSyntax> modifiers;
                    for (auto dimension = dimensions.rbegin(); dimension != dimensions.rend(); ++dimension)
                    {
                        auto* count =
                            arena.make<ast::AstNode>(ast::AstNodeKind::IntegerLiteralExpression, syntax->range());
                        count->setTokenKind(lexer::TokenKind::IntegerLiteral);
                        count->setText(std::to_string(*dimension));
                        count->setIntegerValue(*dimension);
                        ast::TypeModifierSyntax modifier;
                        modifier.kind = ast::TypeModifierSyntaxKind::Array;
                        modifier.arrayCount = count;
                        modifier.range = syntax->range();
                        modifiers.push_back(modifier);
                    }
                    ast::TypeModifierSyntax pointer;
                    pointer.importedCRestrict = type.isRestrict;
                    modifiers.push_back(pointer);
                    value->prependModifiers(modifiers);
                    return value;
                }
                // These projection helpers reject volatile pointees. Preserve the
                // qualification in the syntax while resolving the underlying type.
                interop::CppType unqualified = type;
                bool pointeeVolatile = false;
                if (type.kind == interop::CppTypeKind::Pointer && type.element &&
                    type.element->kind != interop::CppTypeKind::Pointer && type.element->isVolatile)
                {
                    auto element = std::make_shared<interop::CppType>(*type.element);
                    element->isVolatile = false;
                    unqualified.element = std::move(element);
                    pointeeVolatile = true;
                }
                // C3-01: `_Float16` is NativeSharp.Core.Numerics.Half, as in a function's own signature. / `_Float16`
                //     es NativeSharp.Core.Numerics.Half, como en la firma de una funcion.
                if (unqualified.kind == interop::CppTypeKind::Floating && unqualified.sizeBits == 16U)
                {
                    auto* value = arena.make<ast::TypeSyntax>(syntax->range(), lexer::TokenKind::Identifier,
                                                              std::string("NativeSharp.Core.Numerics.Half"));
                    value->prependModifiers(cppPointerModifiers(type));
                    value->setPointeeVolatile(pointeeVolatile);
                    return value;
                }
                if (const auto builtin = cppAliasBuiltinType(unqualified))
                {
                    auto* value =
                        arena.make<ast::TypeSyntax>(syntax->range(), builtin->token, std::string(builtin->name));
                    value->prependModifiers(cppPointerModifiers(type));
                    value->setPointeeConst(builtin->pointeeConst);
                    value->setPointeeVolatile(pointeeVolatile);
                    // C3-02: a narrow `_BitInt(N)` value keeps N for the callback type. / Un valor `_BitInt(N)`
                    //     estrecho conserva N para el tipo de callback.
                    if (type.kind != interop::CppTypeKind::Pointer && type.bitIntWidth && type.sizeBits &&
                        *type.bitIntWidth < *type.sizeBits && *type.bitIntWidth < 128U)
                    {
                        value->setCppBitIntWidth(static_cast<std::uint8_t>(*type.bitIntWidth));
                    }
                    return value;
                }
                const auto enumType = cppAliasEnumType(unqualified);
                const auto recordType = cppAliasRecordType(unqualified);
                const std::string name = enumType ? enumType->name : recordType ? recordType->name : std::string{};
                const std::string canonical = enumType     ? enumType->name
                                              : recordType ? recordType->canonicalName
                                                           : std::string{};
                if (name.empty())
                {
                    return nullptr;
                }
                const auto found = std::find_if(
                    cppImportedTypes_.begin(), cppImportedTypes_.end(),
                    [&](const auto& item)
                    {
                        return item.projectOrdinal == selected->projectOrdinal &&
                               item.identity.fullyQualifiedName() == canonical &&
                               compatibleUsr(enumType ? enumType->clangUsr : recordType->clangUsr, item.clangUsr) &&
                               item.deferredImportError.empty() &&
                               (enumType ? item.enumBase && item.enumBase->token == enumType->base.token
                                         : item.kind == NamedTypeDeclarationKind::Struct);
                    });
                if (found == cppImportedTypes_.end())
                {
                    return nullptr;
                }
                auto* value = arena.make<ast::TypeSyntax>(syntax->range(), lexer::TokenKind::Identifier, name);
                value->setOriginProjectOrdinal(selected->projectOrdinal);
                value->setOriginNamespace("");
                value->prependModifiers(cppPointerModifiers(type));
                value->setPointeeConst(enumType ? enumType->pointeeConst : recordType->pointeeConst);
                value->setPointeeVolatile(pointeeVolatile);
                return value;
            };
            auto* result = makeType(makeType, signature.returnType, 0);
            std::vector<ast::TypeSyntax*> parameters;
            for (const auto& parameter : signature.parameterTypes)
            {
                parameters.push_back(makeType(makeType, parameter, 0));
            }
            if (!result || std::find(parameters.begin(), parameters.end(), nullptr) != parameters.end())
            {
                return report(diagnostics::DiagnosticId::InvalidUsingTarget,
                              "C callback signature contains an unavailable type");
            }
            auto* mutableSyntax = const_cast<ast::TypeSyntax*>(syntax);
            if (functionTypeAlias)
            {
                mutableSyntax->removeFirstModifier(); // FA1
            }
            mutableSyntax->setBaseTokenKind(lexer::TokenKind::Invalid);
            mutableSyntax->setBaseName("$function");
            mutableSyntax->setFunction();
            mutableSyntax->setFunctionCarrier(ast::FunctionTypeCarrierSyntaxKind::Pointer);
            mutableSyntax->setFunctionCallingConvention(convention);
            mutableSyntax->setFunctionReturnType(result);
            mutableSyntax->setFunctionVariadic(signature.variadic || !signature.hasPrototype); // C3-08
            for (auto* parameter : parameters)
            {
                mutableSyntax->addTypeArgument(parameter);
            }
            return true;
        }
        const auto& aliasType = selected->declaration.underlyingType;
        // EN: VA1. An alias of a 128-, 256- or 512-bit Clang vector (`typedef __m128 V;`) names the
        //     NativeSharp.Core.Numerics carrier that a function's vector parameter or result takes (T19-036), so a
        //     local, field or parameter of the alias type holds the value such a function returns. The name is
        //     resolved from the use site; without NativeSharp.Core the carrier is reported as an unknown type.
        if (const auto* carrier = interop::cppVectorCarrier(aliasType);
            carrier != nullptr && aliasType.sizeBits &&
            (*aliasType.sizeBits == 128 || *aliasType.sizeBits == 256 || *aliasType.sizeBits == 512) &&
            !aliasType.isConst && !aliasType.isVolatile && !syntax->isPointeeConst())
        {
            auto* mutableSyntax = const_cast<ast::TypeSyntax*>(syntax);
            mutableSyntax->setBaseTokenKind(lexer::TokenKind::Identifier);
            mutableSyntax->setBaseName(std::string(carrier->name));
            return true;
        }
        if (selected->targetTriple == "x86_64-pc-windows-msvc" && aliasType.kind == interop::CppTypeKind::Pointer &&
            aliasType.element && aliasType.element->isVolatile &&
            aliasType.element->kind != interop::CppTypeKind::Pointer)
        {
            auto unqualifiedElement = std::make_shared<interop::CppType>(*aliasType.element);
            unqualifiedElement->isVolatile = false;
            interop::CppType normalized = aliasType;
            normalized.element = std::move(unqualifiedElement);
            const auto volatileAlias = cppAliasBuiltinType(normalized);
            // EN: C1-03. More pointers over the alias (`VolatileIntPtr*`) keep the volatile base (`int volatile**`);
            //     a qualifier written on the alias (`VolatileIntPtr const*`) qualifies the alias's own pointer
            //     object, the deepest intermediate level of the written stars.
            // ES: C1-03. Mas punteros sobre el alias conservan la base volatile; un calificador escrito sobre el
            //     alias califica el objeto puntero del propio alias, el nivel intermedio mas profundo de las
            //     estrellas escritas.
            const std::size_t written = syntax->modifiers().size();
            const bool onlyPointers = std::all_of(syntax->modifiers().begin(), syntax->modifiers().end(),
                                                  [](const ast::TypeModifierSyntax& modifier)
                                                  {
                                                      return modifier.kind == ast::TypeModifierSyntaxKind::Pointer;
                                                  });
            const bool aliasObjectQualified = syntax->isPointeeConst() || syntax->isPointeeVolatile();
            if (!volatileAlias || volatileAlias->pointerDepth != 1 || !onlyPointers ||
                (aliasObjectQualified && (written == 0 || written - 1U >= language::kMaxPointerLevelQualifierDepth)))
            {
                return report(diagnostics::DiagnosticId::InvalidUsingTarget,
                              "C/C++ volatile pointer alias cannot yet be represented safely: '" + syntax->baseName() +
                                  "'");
            }
            auto* mutableSyntax = const_cast<ast::TypeSyntax*>(syntax);
            std::uint8_t levels = syntax->pointerLevelQualifiers();
            if (syntax->isPointeeConst())
            {
                levels |= language::pointerLevelConstBit(written - 1U);
            }
            if (syntax->isPointeeVolatile())
            {
                levels |= language::pointerLevelVolatileBit(written - 1U);
            }
            mutableSyntax->setBaseTokenKind(volatileAlias->token);
            mutableSyntax->setBaseName(std::string(volatileAlias->name));
            mutableSyntax->prependModifiers(cppPointerModifiers(aliasType));
            mutableSyntax->setPointeeConst(volatileAlias->pointeeConst);
            mutableSyntax->setPointeeVolatile();
            mutableSyntax->setPointerLevelQualifiers(levels);
            return true;
        }
        const auto mapped = cppAliasBuiltinType(aliasType);
        if (selected->targetTriple != "x86_64-pc-windows-msvc" || !mapped ||
            (mapped->pointeeConst && !syntax->modifiers().empty()) ||
            (syntax->isPointeeConst() && mapped->pointerDepth != 0))
        {
            return report(diagnostics::DiagnosticId::InvalidUsingTarget,
                          "C/C++ type alias cannot yet be represented without losing type information: '" +
                              syntax->baseName() + "'");
        }
        auto* mutableSyntax = const_cast<ast::TypeSyntax*>(syntax);
        mutableSyntax->setBaseTokenKind(mapped->token);
        mutableSyntax->setBaseName(std::string(mapped->name));
        mutableSyntax->prependModifiers(cppPointerModifiers(selected->declaration.underlyingType));
        mutableSyntax->setPointeeConst(mutableSyntax->isPointeeConst() || mapped->pointeeConst);
        return true;
    }
    return true;
}

std::optional<std::size_t> ProjectNameLookup::findInaccessibleNestedType(
    std::size_t projectOrdinal, const std::vector<std::string>& namespaceSegments, const std::string& writtenName) const
{
    if (projectOrdinal >= nestedSourceNamesByModule_.size())
    {
        return std::nullopt;
    }
    for (std::size_t depth = namespaceSegments.size() + 1; depth > 0; --depth)
    {
        const std::string candidate =
            appendQualified(std::span<const std::string>(namespaceSegments.data(), depth - 1), writtenName);
        const auto iterator = nestedSourceNamesByModule_[projectOrdinal].find(candidate);
        if (iterator != nestedSourceNamesByModule_[projectOrdinal].end())
        {
            return iterator->second;
        }
    }
    return std::nullopt;
}

std::optional<std::string> ProjectNameLookup::resolveNamespaceTarget(std::size_t projectOrdinal,
                                                                     const std::vector<std::string>& namespaceSegments,
                                                                     const std::string& target) const
{
    return resolveQualifiedNamespaceTarget(namespaceSegments, target,
                                           [&](const std::string& candidate)
                                           {
                                               return namespaceExistsVisible(projectOrdinal, candidate);
                                           });
}

} // namespace nativesharp::frontend
