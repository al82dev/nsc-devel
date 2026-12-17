#include "nativesharp/Frontend/ProjectMemberModel.h"
#include "../Internal/EnumInitializerResolver.h"
#include "../Internal/AnonymousMemberPromotionVisitState.h"
#include "../Internal/EnumValue.h"
#include "../Internal/EnumSuccessor.h"

#include "nativesharp/Language/AggregateSemantics.h"
#include "nativesharp/Language/CallableSemantics.h"
#include "nativesharp/Language/AbiSemantics.h"
#include "nativesharp/Language/TraitSemantics.h"
#include "nativesharp/Language/GenericSemantics.h"
#include "nativesharp/Language/CoroutineSemantics.h"
#include "nativesharp/Frontend/ProjectGenericModel.h"
#include "nativesharp/Compilation/ProjectGraph.h"

#include "nativesharp/Frontend/EnumUnderlyingType.h"
#include "nativesharp/Frontend/ProjectIntegerEvaluator.h"
#include "nativesharp/Frontend/PrecompiledMemberIdentityIndex.h"
#include "nativesharp/Frontend/ProjectTypeConversion.h"

#include "nativesharp/Diagnostics/DiagnosticEngine.h"
#include "nativesharp/Diagnostics/DiagnosticId.h"
#include "nativesharp/Diagnostics/DiagnosticSeverity.h"
#include "nativesharp/Lexer/TokenKind.h"

#include <algorithm>
#include <cctype>
#include <deque>
#include <filesystem>
#include <functional>
#include <limits>
#include <sstream>
#include <string>
#include <vector>
#include <unordered_map>
#include <unordered_set>
#include <utility>

namespace nativesharp::frontend
{

bool ProjectMemberModel::isPartialEventMerge(const ClassMemberSymbol& symbol,
                                             const ClassMemberSymbol& previous) noexcept
{
    // NS304-T12-F05: a partial event (and its synthesized backing storage) merges;
    // the add/remove accessors merge in the ordinary method path (F02).
    return symbol.syntax != nullptr && previous.syntax != nullptr &&
           ((symbol.syntax->auxiliaryText().find("partial-event") != std::string::npos &&
             previous.syntax->auxiliaryText().find("partial-event") != std::string::npos) ||
            (symbol.syntax->auxiliaryText().find("event-backing:") != std::string::npos &&
             previous.syntax->auxiliaryText().find("event-backing:") != std::string::npos));
}

bool ProjectMemberModel::isPartialMethodMerge(const ClassMemberSymbol& symbol,
                                              const ClassMemberSymbol& previous) noexcept
{
    return (symbol.kind == ClassMemberKind::Method || symbol.kind == ClassMemberKind::Constructor) &&
           symbol.syntax != nullptr && previous.syntax != nullptr &&
           symbol.syntax->auxiliaryText().find("partial-method") != std::string::npos &&
           previous.syntax->auxiliaryText().find("partial-method") != std::string::npos;
}

void ProjectMemberModel::mergePartialMethod(const ClassMemberSymbol& symbol, const ClassMemberSymbol& previous,
                                            const NamedTypeDeclaration& type,
                                            diagnostics::DiagnosticEngine& diagnostics) const
{
    // NS304-T12-F02: a partial method signature and its defining body merge.
    // Attach the body to the signature (which must carry no body) and drop the
    // defining declaration.
    if (previous.syntax->first() == nullptr && symbol.syntax->first() != nullptr)
    {
        const_cast<ast::AstNode*>(previous.syntax)->setFirst(symbol.syntax->first());
    }
    else if (previous.syntax->first() != nullptr && symbol.syntax->first() != nullptr)
    {
        reportDuplicate(symbol, previous, diagnostics,
                        "partial method '" + symbol.name + "' has more than one defining body in type '" +
                            type.identity.fullyQualifiedName() + "'");
    }
}

namespace
{
bool hasMethodDeclarationMarker(const ClassMemberSymbol& member) noexcept
{
    return member.kind == ClassMemberKind::Method && member.syntax != nullptr &&
           member.syntax->auxiliaryText().find("method-declaration") != std::string::npos;
}
} // namespace

bool ProjectMemberModel::isUndefinedMethodDeclaration(const ClassMemberSymbol& member) noexcept
{
    return hasMethodDeclarationMarker(member) && member.syntax->first() == nullptr;
}

bool ProjectMemberModel::isMethodDeclarationMerge(const ClassMemberSymbol& symbol,
                                                  const ClassMemberSymbol& previous) noexcept
{
    return symbol.kind == ClassMemberKind::Method && previous.kind == ClassMemberKind::Method &&
           symbol.syntax != nullptr && previous.syntax != nullptr &&
           (hasMethodDeclarationMarker(symbol) || hasMethodDeclarationMarker(previous));
}

void ProjectMemberModel::mergeMethodDeclaration(const ClassMemberSymbol& symbol, const ClassMemberSymbol& previous,
                                                const NamedTypeDeclaration& type,
                                                diagnostics::DiagnosticEngine& diagnostics) const
{
    // EN: BM1. A declaration written with `;` and another declaration of the same method (same signature) in the
    //     type are one method. The first one is kept, with its parameters and default values, and receives the
    //     body of the other one when it has none. Both must declare the method the same way, because the body is
    //     analyzed against the kept declaration: same result type, static, accessibility, virtual, override and
    //     sealed modifiers, effects, error type and parameter names; default values belong to the first one.
    const std::string name = type.identity.fullyQualifiedName() + "." + symbol.name;
    std::string difference;
    if (symbol.declaredTypeKey != previous.declaredTypeKey || symbol.isReferenceReturn != previous.isReferenceReturn)
    {
        difference = "result type";
    }
    else if (symbol.isStatic != previous.isStatic)
    {
        difference = "static modifier";
    }
    else if (symbol.accessibility != previous.accessibility)
    {
        difference = "accessibility";
    }
    else if (symbol.isVirtual != previous.isVirtual || symbol.isOverride != previous.isOverride ||
             symbol.isSealed != previous.isSealed)
    {
        difference = "virtual, override or sealed modifiers";
    }
    else if (symbol.effects.bits() != previous.effects.bits() ||
             symbol.declaredErrorTypeKey != previous.declaredErrorTypeKey)
    {
        difference = "effects or error type";
    }
    else if (symbol.parameters.size() != previous.parameters.size())
    {
        difference = "parameters";
    }
    else
    {
        for (std::size_t index = 0; index < symbol.parameters.size(); ++index)
        {
            if (symbol.parameters[index].name != previous.parameters[index].name)
            {
                difference = "parameter names";
                break;
            }
            if (symbol.parameters[index].defaultValueSyntax != nullptr)
            {
                difference = "default values (declare them only on the first declaration)";
                break;
            }
        }
    }
    if (!difference.empty())
    {
        reportDuplicate(symbol, previous, diagnostics, "declarations of method '" + name + "' differ in " + difference);
        return;
    }
    if (previous.syntax->first() != nullptr && symbol.syntax->first() != nullptr)
    {
        reportDuplicate(symbol, previous, diagnostics, "method '" + name + "' has more than one definition");
        return;
    }
    if (previous.syntax->first() == nullptr && symbol.syntax->first() != nullptr)
    {
        const_cast<ast::AstNode*>(previous.syntax)->setFirst(symbol.syntax->first());
    }
}

void ProjectMemberModel::validateUndefinedMethodDeclarations(diagnostics::DiagnosticEngine& diagnostics) const
{
    // EN: BM1. A virtual, override or sealed method fills a slot of its type's virtual table, so a declaration of
    //     one needs a definition even when no call names it.
    for (const ClassMemberSymbol& member : members_)
    {
        if (!isUndefinedMethodDeclaration(member) || (!member.isVirtual && !member.isOverride && !member.isSealed))
        {
            continue;
        }
        diagnostics.report(diagnostics::DiagnosticId::ExpectedDeclaration, diagnostics::DiagnosticSeverity::Error,
                           member.range,
                           "virtual, override or sealed method '" + member.name + "' is declared without a definition");
    }
}

bool ProjectMemberModel::controlledSpecializationsMayCoexist(const ClassMemberSymbol& symbol,
                                                             const ClassMemberSymbol& previous) const
{
    if (symbol.kind != ClassMemberKind::Method || genericModel_ == nullptr ||
        !symbol.genericTemplateOrdinal.has_value() || !previous.genericTemplateOrdinal.has_value() ||
        *symbol.genericTemplateOrdinal >= genericModel_->templates().size() ||
        *previous.genericTemplateOrdinal >= genericModel_->templates().size())
    {
        return false;
    }
    return genericModel_->templates()[*symbol.genericTemplateOrdinal].specializationFamilyKey ==
           genericModel_->templates()[*previous.genericTemplateOrdinal].specializationFamilyKey;
}

bool ProjectMemberModel::memberConflictsWithPrevious(ClassMemberSymbol& symbol, ClassMemberSymbol& previous,
                                                     const NamedTypeDeclaration& type,
                                                     diagnostics::DiagnosticEngine& diagnostics) const
{
    const bool partialEventMerge = isPartialEventMerge(symbol, previous);
    if ((symbol.kind == ClassMemberKind::Field || symbol.kind == ClassMemberKind::Event ||
         previous.kind == ClassMemberKind::Field || previous.kind == ClassMemberKind::Event) &&
        !partialEventMerge)
    {
        reportDuplicate(symbol, previous, diagnostics,
                        "member name '" + symbol.name + "' conflicts with an existing member in class '" +
                            type.identity.fullyQualifiedName() + "'");
        return true;
    }
    if (partialEventMerge)
    {
        return true;
    }
    if (symbol.kind != previous.kind || symbol.signatureKey != previous.signatureKey ||
        (symbol.kind == ClassMemberKind::Constructor && symbol.isStatic != previous.isStatic))
    {
        return false;
    }
    if (isPartialMethodMerge(symbol, previous))
    {
        mergePartialMethod(symbol, previous, type, diagnostics);
        return true;
    }
    if (isMethodDeclarationMerge(symbol, previous))
    {
        mergeMethodDeclaration(symbol, previous, type, diagnostics);
        return true;
    }
    // F06 validates the complete declaration family after semantic constraint
    // normalization. Let its closed candidates coexist here so the ordinary
    // overload resolver can later apply that proven partial order.
    if (controlledSpecializationsMayCoexist(symbol, previous))
    {
        return false;
    }
    // L12: distinct overloads in an open generic type (e.g. `operator *(V2<T>, T)` and
    // `operator *(V2<T>, float)`) may collapse to the same closed signature (`T = float`).
    // Let them coexist with distinct mangled symbols and rank concrete over generic in overload resolution.
    if (!symbol.genericTemplateParamSignature.empty() && !previous.genericTemplateParamSignature.empty() &&
        symbol.genericTemplateParamSignature != previous.genericTemplateParamSignature)
    {
        symbol.genericSignatureCollision = true;
        previous.genericSignatureCollision = true;
        return false;
    }
    const std::string category = symbol.kind == ClassMemberKind::Constructor  ? "constructor"
                                 : symbol.kind == ClassMemberKind::Destructor ? "destructor"
                                                                              : "method";
    reportDuplicate(symbol, previous, diagnostics,
                    "duplicate " + category + " signature '" + symbol.signatureKey + "' in type '" +
                        type.identity.fullyQualifiedName() +
                        (symbol.kind == ClassMemberKind::Method && !symbol.isUserConversion
                             ? "'; return type is not part of overload identity"
                             : "'"));
    return true;
}

bool ProjectMemberModel::isDuplicateMember(ClassMemberSymbol& symbol, const NamedTypeDeclaration& type,
                                           const std::unordered_map<std::string, std::vector<std::size_t>>& byName,
                                           diagnostics::DiagnosticEngine& diagnostics)
{
    const auto sameName = byName.find(symbol.name);
    if (sameName == byName.end())
    {
        return false;
    }
    for (const std::size_t previousOrdinal : sameName->second)
    {
        if (previousOrdinal >= members_.size())
        {
            continue;
        }
        if (memberConflictsWithPrevious(symbol, members_[previousOrdinal], type, diagnostics))
        {
            return true;
        }
    }
    return false;
}

void ProjectMemberModel::appendCollectedMember(ClassMemberSymbol symbol, std::size_t typeOrdinal,
                                               const ast::AstNode* memberNode,
                                               std::unordered_map<std::string, std::vector<std::size_t>>& byName)
{
    const std::size_t memberOrdinal = members_.size();
    members_.push_back(std::move(symbol));
    membersByType_[typeOrdinal].push_back(memberOrdinal);
    if (members_[memberOrdinal].kind == ClassMemberKind::Constructor && !members_[memberOrdinal].isStatic)
    {
        constructorsByType_[typeOrdinal].push_back(memberOrdinal);
    }
    membersByName_[typeOrdinal][members_[memberOrdinal].name].push_back(memberOrdinal);
    memberBySyntax_.emplace(memberNode, memberOrdinal);
    byName[members_[memberOrdinal].name].push_back(memberOrdinal);
}

void ProjectMemberModel::collectTypeMember(std::size_t typeOrdinal, const NamedTypeDeclaration& type,
                                           std::size_t partOrdinal, const NamedTypeDeclarationPart& part,
                                           const ast::AstNode* memberNode, std::size_t declarationOrdinal,
                                           const ProjectNameLookup& nameLookup,
                                           std::unordered_map<std::string, std::vector<std::size_t>>& byName,
                                           diagnostics::DiagnosticEngine& diagnostics)
{
    ClassMemberSymbol symbol;
    initializeMemberIdentity(symbol, typeOrdinal, partOrdinal, declarationOrdinal, part, memberNode);
    applyMemberGenericSpecialization(symbol, memberNode);
    applyMemberOrigin(symbol, part, memberNode);
    const bool isAsyncMethod = initializeMemberDeclaredType(symbol, type, memberNode, nameLookup, diagnostics);
    initializeMemberPointerAndOwnership(symbol, memberNode);
    initializeMemberLifetimeContract(symbol, memberNode);
    validateMemberReferenceContract(symbol, diagnostics);
    validateMemberFieldLifetime(symbol, type, diagnostics);
    validateMemberViewField(symbol, type, nameLookup, diagnostics);
    initializeMemberEffects(symbol, memberNode, isAsyncMethod);
    initializeMemberStorageModifiers(symbol, type, memberNode);
    validateVolatileMember(symbol, nameLookup, diagnostics);
    validateReadonlyStructMember(symbol, type, diagnostics);
    validateStaticOwnedMember(symbol, diagnostics);
    initializeMemberDispatchAndInterop(symbol, type, memberNode, diagnostics);
    applyExplicitMemberLayout(symbol, type, memberNode, diagnostics);
    initializeGeneratedMemberMetadata(symbol, memberNode);
    initializeAccessorMetadata(symbol);
    validateEventMember(symbol, nameLookup, diagnostics);
    if (symbol.kind == ClassMemberKind::Method || symbol.kind == ClassMemberKind::Constructor)
    {
        finalizeCallableMember(symbol, type, memberNode, nameLookup, diagnostics);
    }
    else if (symbol.kind == ClassMemberKind::Destructor)
    {
        symbol.signatureKey = symbol.name + "()";
    }
    else
    {
        symbol.signatureKey = symbol.name;
    }
    validateInlineArraySignature(symbol, diagnostics);
    validateCAbiMember(symbol, type, memberNode, nameLookup, diagnostics);
    validateUserOperator(symbol, type, diagnostics);
    validateUserConversion(symbol, type, diagnostics);
    if (genericModel_ != nullptr &&
        (symbol.kind == ClassMemberKind::Method || symbol.kind == ClassMemberKind::Constructor))
    {
        if (const GenericSpecializationRecord* spec =
                genericModel_->specializationForTypeKey("type:" + type.identity.key());
            spec != nullptr && spec->templateSyntax != nullptr && spec->specializedSyntax != nullptr)
        {
            const auto& specChildren = spec->specializedSyntax->children();
            const auto& tmplChildren = spec->templateSyntax->children();
            const auto foundIt = std::find(specChildren.begin(), specChildren.end(), memberNode);
            if (foundIt != specChildren.end())
            {
                const std::size_t childIdx = static_cast<std::size_t>(foundIt - specChildren.begin());
                if (childIdx < tmplChildren.size() && tmplChildren[childIdx] != nullptr &&
                    tmplChildren[childIdx]->kind() == memberNode->kind())
                {
                    std::unordered_set<std::string_view> genParams;
                    for (const std::string& gp : spec->templateSyntax->genericParameters())
                    {
                        if (!gp.empty())
                        {
                            genParams.insert(gp);
                        }
                    }
                    std::function<void(const ast::TypeSyntax*, std::string&, bool&)> describe =
                        [&](const ast::TypeSyntax* ts, std::string& out, bool& usesGen)
                    {
                        if (ts == nullptr)
                        {
                            return;
                        }
                        if (ts->typeArguments().empty() && genParams.contains(ts->baseName()))
                        {
                            usesGen = true;
                        }
                        out += ts->baseName();
                        if (!ts->typeArguments().empty())
                        {
                            out.push_back('<');
                            for (std::size_t ai = 0; ai < ts->typeArguments().size(); ++ai)
                            {
                                if (ai != 0)
                                {
                                    out.push_back(',');
                                }
                                describe(ts->typeArguments()[ai], out, usesGen);
                            }
                            out.push_back('>');
                        }
                        for (const ast::TypeModifierSyntax& mod : ts->modifiers())
                        {
                            out.push_back('#');
                            out += std::to_string(static_cast<int>(mod.kind));
                        }
                    };
                    std::string tmplSig;
                    std::vector<bool> subMask;
                    for (const ast::AstNode* param : tmplChildren[childIdx]->children())
                    {
                        if (param == nullptr || param->kind() != ast::AstNodeKind::ParameterDeclaration)
                        {
                            continue;
                        }
                        if (!tmplSig.empty())
                        {
                            tmplSig.push_back(',');
                        }
                        bool usesGen = false;
                        describe(param->typeSyntax(), tmplSig, usesGen);
                        subMask.push_back(usesGen);
                    }
                    if (subMask.size() == symbol.parameters.size())
                    {
                        symbol.genericTemplateParamSignature = std::move(tmplSig);
                        symbol.genericParamSubstituted = std::move(subMask);
                    }
                }
            }
        }
    }
    captureSnapshotMember(part, symbol);
    if (isDuplicateMember(symbol, type, byName, diagnostics))
    {
        return;
    }
    // NSMeta X4-06 (X3-07 in lib): a precompiled class's further interface pointers keep their compiler name. / Los
    //     punteros de interfaz adicionales de una clase precompilada recuperan su nombre del compilador.
    if (symbol.cppInterfaceTypeOrdinal && symbol.name.starts_with("__nsc_cpp_interface_vptr__"))
    {
        symbol.name = "__nsc_cpp_interface_vptr";
    }
    appendCollectedMember(std::move(symbol), typeOrdinal, memberNode, byName);
}

bool ProjectMemberModel::collectTypeMembers(std::size_t typeOrdinal, const NamedTypeDeclaration& type,
                                            const ProjectNameLookup& nameLookup,
                                            diagnostics::DiagnosticEngine& diagnostics)
{
    std::unordered_map<std::string, std::vector<std::size_t>> byName;
    std::unordered_map<std::string, const ast::AstNode*> propertyDeclarations;
    std::unordered_map<std::string, const ast::AstNode*> ordinaryDeclarations;
    validateTypeLifetimeConstraints(type, diagnostics);
    for (std::size_t partOrdinal = 0; partOrdinal < type.parts.size(); ++partOrdinal)
    {
        collectTypePartMembers(typeOrdinal, type, partOrdinal, type.parts[partOrdinal], nameLookup, byName,
                               propertyDeclarations, ordinaryDeclarations, diagnostics);
    }
    // EN: X3-04. A class that implements an abstract C++ interface holds the object C++ sees: its vtable pointer
    //     and the NativeSharp object, two hidden pointer fields that the conversion to the interface pointer binds.
    // ES: X3-04. Una clase que implementa una interfaz C++ abstracta guarda el objeto que ve C++: su puntero de
    //     vtable y el objeto NativeSharp, dos campos puntero ocultos que enlaza la conversion al puntero de interfaz.
    // X3-07: one adapter per C++ base, so a class may implement several interfaces (COM). / Un adaptador por base
    //     C++: una clase puede implementar varias interfaces.
    std::size_t interfaceIndex = 0;
    if (type.kind == NamedTypeDeclarationKind::Class)
    {
        for (const NamedTypeDeclarationPart& part : type.parts)
        {
            if (part.syntax == nullptr)
            {
                continue;
            }
            std::vector<const ast::TypeSyntax*> bases(part.syntax->typeSyntaxes().begin(),
                                                      part.syntax->typeSyntaxes().end());
            if (bases.empty() && part.syntax->typeSyntax() != nullptr)
            {
                bases.push_back(part.syntax->typeSyntax());
            }
            for (const ast::TypeSyntax* base : bases)
            {
                const auto ordinal = base != nullptr ? nameLookup.resolvedTypeOrdinal(base) : std::nullopt;
                const auto* imported = ordinal ? nameLookup.cppImportedType(*ordinal) : nullptr;
                if (imported == nullptr || imported->cppInterfaceMethods.empty())
                {
                    continue;
                }
                // Reserve the base record and both pointers emitted by ClangSession's adapter: the NativeSharp
                // receiver and the optional ownership transfer. Round the whole storage to the base alignment.
                // Reservar el record base y ambos punteros que emite el adaptador: receptor y transferencia de
                // propiedad opcional. Redondear todo el almacenamiento a la alineacion de la base.
                const std::uint64_t recordBytes = imported->objectLayout ? imported->objectLayout->sizeBytes : 8;
                const std::uint64_t recordAlignment =
                    imported->objectLayout ? std::max<std::uint64_t>(imported->objectLayout->alignmentBytes, 8) : 8;
                const std::uint64_t adapterBytes =
                    ((recordBytes + 7) / 8 * 8 + 16 + recordAlignment - 1) / recordAlignment * recordAlignment;
                std::vector<std::string> names{"__nsc_cpp_interface_vptr"};
                for (std::uint64_t slot = 1; slot < adapterBytes / 8; ++slot)
                {
                    names.push_back("__nsc_cpp_interface_" + std::to_string(interfaceIndex) + "_" +
                                    std::to_string(slot));
                }
                ++interfaceIndex;
                for (const std::string& name : names)
                {
                    ClassMemberSymbol field;
                    field.kind = ClassMemberKind::Field;
                    field.accessibility = ClassMemberAccessibility::Private;
                    field.declaringTypeOrdinal = typeOrdinal;
                    field.name = name;
                    field.declaredTypeKey = "builtin:void*";
                    field.isCompilerGenerated = true;
                    field.cppInterfaceTypeOrdinal = *ordinal;
                    // NSC-CPP-BASE-ALIGN16: the adapter storage starts aligned to the record. / El almacenamiento del
                    //     adaptador empieza alineado al record.
                    if (&name == &names.front() && recordAlignment > 8)
                    {
                        field.explicitFieldAlignment = recordAlignment;
                    }
                    const auto memberOrdinal = members_.size();
                    members_.push_back(std::move(field));
                    membersByType_[typeOrdinal].push_back(memberOrdinal);
                    membersByName_[typeOrdinal][name].push_back(memberOrdinal);
                }
            }
        }
    }
    return !diagnostics.hasErrors();
}
} // namespace nativesharp::frontend
