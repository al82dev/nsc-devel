#include "nativesharp/Frontend/ProjectMethodBodyModel.h"

#include "MethodBodyInternals.h"
#include "CppFlexiblePointerAlignment.h"
#include "CppVolatileAliasContract.h"

#include "nativesharp/Diagnostics/DiagnosticEngine.h"
#include "nativesharp/Diagnostics/DiagnosticId.h"
#include "nativesharp/Diagnostics/DiagnosticSeverity.h"
#include "nativesharp/Frontend/EnumUnderlyingType.h"
#include "nativesharp/Frontend/IntegerLiteralTyping.h"
#include "nativesharp/Frontend/ProjectConversionClassifier.h"
#include "nativesharp/Frontend/ProjectGenericConstraintModel.h"
#include "nativesharp/Frontend/ProjectGenericModel.h"
#include "nativesharp/Frontend/ProjectIntegerEvaluator.h"
#include "nativesharp/Frontend/ProjectMemberAccessibility.h"
#include "nativesharp/Frontend/ProjectReferenceEscapeEvaluator.h"
#include "nativesharp/Frontend/ReadonlyReferenceReturn.h"
#include "nativesharp/Language/AbiSemantics.h"
#include "nativesharp/Language/CallableSemantics.h"
#include "nativesharp/Language/ExpressionErgonomics.h"
#include "nativesharp/Language/MemoryModel.h"
#include "nativesharp/Language/TraitSemantics.h"
#include "nativesharp/Lexer/TokenKind.h"

#include <algorithm>
#include <cstdint>
#include <functional>
#include <limits>
#include <optional>
#include <ranges>
#include <string>
#include <string_view>
#include <unordered_set>
#include <utility>
#include <vector>

namespace nativesharp::frontend
{
using lexer::TokenKind;
using method_body_detail::pointerContract;

namespace
{
// Private markers exchanged by member binding and call binding; they never escape the body model.
constexpr const char* kStructRootFacadeTypeKey = "<struct-root-facade>";
constexpr const char* kEnumRootFacadeTypeKey = "<enum-root-facade>";
constexpr const char* kIteratorFacadeTypeKey = "<iterator-facade>";

std::string typeCandidateList(std::span<const std::size_t> candidates, const ProjectNameLookup& lookup)
{
    std::string result;
    for (const std::size_t ordinal : candidates)
    {
        if (ordinal >= lookup.namedTypes().size())
        {
            continue;
        }
        if (!result.empty())
        {
            result += ", ";
        }
        result += lookup.namedTypes()[ordinal].identity.key();
    }
    return result;
}
} // namespace

bool ProjectMethodBodyModel::analyzeQualifiedNamespaceMember(ExpressionResult& result, const ast::AstNode* expression,
                                                             std::size_t methodMemberOrdinal, std::size_t scopeOrdinal,
                                                             diagnostics::DiagnosticEngine& diagnostics,
                                                             bool allowMethodGroup)
{
    if (namespaceFunctionModel_ == nullptr || expression == nullptr)
    {
        return false;
    }
    const bool receiverShadowed = expression->first() != nullptr &&
                                  expression->first()->kind() == ast::AstNodeKind::IdentifierExpression &&
                                  lookupScopeName(scopeOrdinal, expression->first()->text()).has_value();
    if (receiverShadowed)
    {
        return false;
    }
    if (const NamespaceFunctionReferenceBinding* functionReference =
            namespaceFunctionModel_->referenceBinding(expression);
        functionReference != nullptr && functionReference->qualified)
    {
        result = analyzeNamespaceFunctionGroup(expression, *functionReference, methodMemberOrdinal, scopeOrdinal,
                                               diagnostics, allowMethodGroup);
        return true;
    }
    if (const NamespaceStateReferenceBinding* stateReference =
            namespaceFunctionModel_->stateReferenceBinding(expression);
        stateReference != nullptr && stateReference->qualified)
    {
        result = analyzeNamespaceState(expression, *stateReference, methodMemberOrdinal, scopeOrdinal, diagnostics);
        return true;
    }
    return false;
}

bool ProjectMethodBodyModel::memberValueShadowsType(const ast::AstNode* receiverSyntax,
                                                    std::size_t methodMemberOrdinal) const
{
    // A value in lexical/member scope wins over an equally named type. Besides matching the
    // usual expression lookup rule, this is essential for APIs with a property named after its
    // type (`Transform Transform` followed by `Transform.Position`). The old type-first probe
    // interpreted that receiver as the class and then complained that Position was not static.
    if (receiverSyntax->kind() != ast::AstNodeKind::IdentifierExpression)
    {
        return false;
    }
    const std::string& receiverName = receiverSyntax->text();
    const std::vector<std::size_t> candidates = memberCandidates(methodMemberOrdinal, receiverName);
    const bool directValue =
        std::any_of(candidates.begin(), candidates.end(),
                    [&](std::size_t ordinal)
                    {
                        if (ordinal >= memberModel_->members().size())
                        {
                            return false;
                        }
                        const ClassMemberKind kind = memberModel_->members()[ordinal].kind;
                        return kind != ClassMemberKind::Constructor && kind != ClassMemberKind::Destructor;
                    });
    return directValue || !memberCandidates(methodMemberOrdinal, "get_" + receiverName).empty() ||
           !memberCandidates(methodMemberOrdinal, "set_" + receiverName).empty();
}

bool ProjectMethodBodyModel::resolveWrittenMemberType(std::optional<std::size_t>& typeOrdinal,
                                                      std::string& writtenTypeName, const ast::AstNode* receiverSyntax,
                                                      std::size_t methodMemberOrdinal,
                                                      diagnostics::DiagnosticEngine& diagnostics) const
{
    if (receiverSyntax->kind() == ast::AstNodeKind::IdentifierExpression && receiverSyntax->typeSyntax() != nullptr)
    {
        // ID 131. `Caja<int>.Make(...)`. El parser deja el TypeSyntax del tipo CERRADO colgado del
        // identificador cuando la forma escrita llevaba argumentos de tipo. Cuando esta, se
        // resuelve por CLAVE DE TIPO y no por nombre suelto: `resolveTypeIdentifier` busca por
        // `identity.name()`, que para un generico es el nombre ABIERTO, y devolveria la
        // declaracion sin cerrar -- o sea `Caja<T>` donde se escribio `Caja<int>`, y a partir de
        // ahi todo lo que se dedujera del miembro seria de otro tipo.
        //
        // `canonicalTypeKey` es el MISMO servicio que usan la declaracion de un local y el `new`,
        // asi que la clave que sale aqui es la de la monomorfizacion que esas dos ya crearon. Si
        // no existe --se escribio un tipo cerrado que nadie mas usa-- no se resuelve nada y el
        // camino de abajo da el diagnostico de siempre, que es lo correcto: inventar la
        // instanciacion desde un acceso a miembro seria monomorfizar en el sitio equivocado.
        const ast::TypeSyntax* closedType = receiverSyntax->typeSyntax();
        typeOrdinal = namedTypeOrdinalForTypeKey(memberModel_->canonicalTypeKey(closedType, *nameLookup_));
        writtenTypeName = receiverSyntax->text();
        return true;
    }
    const ExpressionTypeNameBinding* binding = nameLookup_->expressionTypeBinding(receiverSyntax);
    if (binding != nullptr)
    {
        writtenTypeName = binding->writtenName;
        if (binding->candidateTypeOrdinals.size() > 1)
        {
            diagnostics.report(diagnostics::DiagnosticId::AmbiguousTypeName, diagnostics::DiagnosticSeverity::Error,
                               receiverSyntax->range(),
                               "ambiguous type name '" + writtenTypeName +
                                   "'; candidates: " + typeCandidateList(binding->candidateTypeOrdinals, *nameLookup_));
            return false;
        }
        if (!binding->candidateTypeOrdinals.empty())
        {
            typeOrdinal = binding->candidateTypeOrdinals.front();
        }
    }
    else if (receiverSyntax->kind() == ast::AstNodeKind::IdentifierExpression)
    {
        typeOrdinal = resolveTypeIdentifier(methodMemberOrdinal, receiverSyntax->text());
        writtenTypeName = receiverSyntax->text();
        const ClassMemberSymbol* context = methodSymbol(methodMemberOrdinal);
        const auto types = nameLookup_->namedTypes();
        if (typeOrdinal.has_value() && *typeOrdinal < types.size() && context != nullptr &&
            context->declaringTypeOrdinal < types.size())
        {
            const NamedTypeDeclaration& candidate = types[*typeOrdinal];
            const std::size_t projectOrdinal = types[context->declaringTypeOrdinal].projectOrdinal;
            if (candidate.kind == NamedTypeDeclarationKind::Class &&
                candidate.accessibility == NamedTypeAccessibility::Internal &&
                !nameLookup_->typeIsVisibleFromProject(projectOrdinal, *typeOrdinal))
            {
                diagnostics.report(diagnostics::DiagnosticId::InvalidMemberAccess,
                                   diagnostics::DiagnosticSeverity::Error, receiverSyntax->range(),
                                   "type '" + candidate.identity.fullyQualifiedName() +
                                       "' is not accessible from this project");
                return false;
            }
        }
    }
    return true;
}

void ProjectMethodBodyModel::configureTypeMemberReceiver(ExpressionResult& receiver, const ast::AstNode* expression,
                                                         std::size_t typeOrdinal, std::string_view writtenTypeName,
                                                         std::size_t methodMemberOrdinal, std::size_t scopeOrdinal)
{
    receiver.typeKey = inheritanceModel_->typeKeyForOrdinal(typeOrdinal);
    receiver.valid = true;
    receiver.receiverSyntax = expression->first();
    receiver.receiverTypeKey = receiver.typeKey;
    receiver.receiverTypeOrdinal = typeOrdinal;
    recordNameBinding(MethodNameBinding{MethodNameBindingKind::TypeReference,
                                        expression->first(),
                                        methodMemberOrdinal,
                                        scopeOrdinal,
                                        std::string(writtenTypeName),
                                        receiver.typeKey,
                                        std::nullopt,
                                        std::nullopt,
                                        {},
                                        expression->first(),
                                        receiver.typeKey,
                                        typeOrdinal,
                                        false});
}

bool ProjectMethodBodyModel::analyzeBaseMemberReceiver(ExpressionResult& receiver, const ast::AstNode* expression,
                                                       std::size_t accessingTypeOrdinal,
                                                       std::size_t methodMemberOrdinal, std::size_t scopeOrdinal,
                                                       diagnostics::DiagnosticEngine& diagnostics)
{
    if (!contextHasImplicitThis(methodMemberOrdinal))
    {
        diagnostics.report(diagnostics::DiagnosticId::InvalidMemberAccess, diagnostics::DiagnosticSeverity::Error,
                           expression->first()->range(),
                           "base is not available in a static member or field initializer");
        return false;
    }
    std::optional<std::size_t> baseType = inheritanceModel_->baseTypeOrdinal(accessingTypeOrdinal);
    if (!baseType.has_value())
    {
        baseType = inheritanceModel_->structBaseTypeOrdinal(accessingTypeOrdinal);
    }
    const bool implicitObjectBase =
        baseType.has_value() && nameLookup_ != nullptr && *baseType < nameLookup_->namedTypes().size() &&
        nameLookup_->namedTypes()[*baseType].identity.fullyQualifiedName() == "NativeSharp.Core.Object";
    bool nativeBaseHasMember = false;
    if (baseType.has_value() && !implicitObjectBase && expression != nullptr && memberModel_ != nullptr)
    {
        auto current = baseType;
        while (current.has_value())
        {
            bool found = !memberModel_->findMembers(*current, expression->text()).empty();
            // Properties may be represented by accessors rather than a member with
            // the source name. They must keep priority over any imported C++ base.
            for (const auto& prefix : {"get_", "set_"})
            {
                for (const std::size_t ordinal : memberModel_->findMembers(*current, prefix + expression->text()))
                {
                    if (ordinal < memberModel_->members().size() && memberModel_->members()[ordinal].isPropertyAccessor)
                    {
                        found = true;
                    }
                }
            }
            if (found)
            {
                nativeBaseHasMember = true;
                break;
            }
            current = inheritanceModel_->baseTypeOrdinal(*current);
        }
    }
    if (!baseType.has_value() || implicitObjectBase || !nativeBaseHasMember)
    {
        // X3b: a NativeSharp class deriving directly from a C++ class (no user NativeSharp base class)
        // resolves `base` to its C++ base (preserving `Object` fallback for Object's own methods).
        std::vector<std::size_t> cppBases;
        if (memberModel_ != nullptr)
        {
            for (const std::size_t ordinal : memberModel_->membersOfType(accessingTypeOrdinal))
            {
                if (ordinal >= memberModel_->members().size())
                {
                    continue;
                }
                const ClassMemberSymbol& field = memberModel_->members()[ordinal];
                if (field.kind == ClassMemberKind::Field && field.name == "__nsc_cpp_interface_vptr" &&
                    field.cppInterfaceTypeOrdinal.has_value())
                {
                    cppBases.push_back(*field.cppInterfaceTypeOrdinal);
                }
            }
        }
        std::optional<std::size_t> selectedCppBase;
        bool ambiguousCppBase = false;
        if (!cppBases.empty() && expression != nullptr && memberModel_ != nullptr)
        {
            for (const std::size_t candidateBase : cppBases)
            {
                if (!memberModel_->findMembers(candidateBase, expression->text()).empty())
                {
                    if (selectedCppBase.has_value() && baseType.has_value() && !implicitObjectBase)
                    {
                        // More than one C++ base offers this name: preserve the ordinary
                        // NativeSharp lookup error instead of choosing one arbitrarily.
                        selectedCppBase.reset();
                        ambiguousCppBase = true;
                        break;
                    }
                    selectedCppBase = candidateBase;
                    if (!baseType.has_value() || implicitObjectBase)
                    {
                        break;
                    }
                }
            }
            if (!selectedCppBase.has_value() && !ambiguousCppBase)
            {
                const bool objectHasMember =
                    implicitObjectBase && !memberModel_->findMembers(*baseType, expression->text()).empty();
                if (!objectHasMember)
                {
                    selectedCppBase = cppBases.front();
                }
            }
        }
        else if (!cppBases.empty())
        {
            selectedCppBase = cppBases.front();
        }
        // Do not redirect a missing member of a NativeSharp base to an unrelated C++ base.
        // A fallback is valid only when the requested member actually exists there.
        if (selectedCppBase.has_value() && baseType.has_value() && !implicitObjectBase && expression != nullptr &&
            memberModel_ != nullptr && memberModel_->findMembers(*selectedCppBase, expression->text()).empty())
        {
            selectedCppBase.reset();
        }
        if (selectedCppBase.has_value())
        {
            // Keep the receiver's value typeKey as the NativeSharp class so HIR ThisValue lowers through
            // wrapCppInterfaceReceiverIfNeeded -> cppInterfaceBindSymbol, while member lookup searches the C++ base.
            receiver.typeKey = inheritanceModel_->typeKeyForOrdinal(accessingTypeOrdinal);
            receiver.valid = true;
            receiver.receiverSyntax = expression->first();
            receiver.receiverTypeKey = receiver.typeKey;
            receiver.receiverTypeOrdinal = selectedCppBase;
            receiver.baseReceiver = true;
            recordNameBinding(MethodNameBinding{MethodNameBindingKind::BaseReference,
                                                expression->first(),
                                                methodMemberOrdinal,
                                                scopeOrdinal,
                                                "base",
                                                receiver.typeKey,
                                                std::nullopt,
                                                std::nullopt,
                                                {},
                                                expression->first(),
                                                receiver.typeKey,
                                                selectedCppBase,
                                                true});
            return true;
        }
        if (!baseType.has_value())
        {
            diagnostics.report(diagnostics::DiagnosticId::InvalidMemberAccess, diagnostics::DiagnosticSeverity::Error,
                               expression->first()->range(),
                               "base cannot be used because the containing class has no base class");
            return false;
        }
    }
    receiver.typeKey = inheritanceModel_->typeKeyForOrdinal(*baseType);
    receiver.valid = true;
    receiver.receiverSyntax = expression->first();
    receiver.receiverTypeKey = receiver.typeKey;
    receiver.receiverTypeOrdinal = baseType;
    receiver.baseReceiver = true;
    recordNameBinding(MethodNameBinding{MethodNameBindingKind::BaseReference,
                                        expression->first(),
                                        methodMemberOrdinal,
                                        scopeOrdinal,
                                        "base",
                                        receiver.typeKey,
                                        std::nullopt,
                                        std::nullopt,
                                        {},
                                        expression->first(),
                                        receiver.typeKey,
                                        baseType,
                                        true});
    return true;
}

bool ProjectMethodBodyModel::resolveMemberReceiver(ExpressionResult& receiver, bool& typeReceiver,
                                                   const ast::AstNode* expression, std::size_t accessingTypeOrdinal,
                                                   std::size_t methodMemberOrdinal, std::size_t scopeOrdinal,
                                                   diagnostics::DiagnosticEngine& diagnostics)
{
    const bool valueReceiver = expression->first()->kind() == ast::AstNodeKind::IdentifierExpression &&
                               (lookupScopeName(scopeOrdinal, expression->first()->text()).has_value() ||
                                memberValueShadowsType(expression->first(), methodMemberOrdinal));
    if (valueReceiver)
    {
        ++partialProjectionReceiverDepth_;
        receiver = analyzeExpression(expression->first(), methodMemberOrdinal, scopeOrdinal, diagnostics);
        --partialProjectionReceiverDepth_;
        if (!receiver.valid || receiver.methodGroup)
        {
            return false;
        }
        receiver.receiverSyntax = expression->first();
        receiver.receiverTypeKey = receiver.typeKey;
        receiver.receiverTypeOrdinal = namedTypeOrdinalForTypeKey(receiver.typeKey);
        return true;
    }
    std::optional<std::size_t> typeOrdinal;
    std::string writtenTypeName;
    if (!resolveWrittenMemberType(typeOrdinal, writtenTypeName, expression->first(), methodMemberOrdinal, diagnostics))
    {
        return false;
    }
    if (typeOrdinal.has_value())
    {
        typeReceiver = true;
        configureTypeMemberReceiver(receiver, expression, *typeOrdinal, writtenTypeName, methodMemberOrdinal,
                                    scopeOrdinal);
        return true;
    }
    if (expression->first()->kind() == ast::AstNodeKind::BaseExpression)
    {
        return analyzeBaseMemberReceiver(receiver, expression, accessingTypeOrdinal, methodMemberOrdinal, scopeOrdinal,
                                         diagnostics);
    }
    ++partialProjectionReceiverDepth_;
    receiver = analyzeExpression(expression->first(), methodMemberOrdinal, scopeOrdinal, diagnostics);
    --partialProjectionReceiverDepth_;
    if (!receiver.valid || receiver.methodGroup)
    {
        return false;
    }
    receiver.receiverSyntax = expression->first();
    receiver.receiverTypeKey = receiver.typeKey;
    receiver.receiverTypeOrdinal = namedTypeOrdinalForTypeKey(receiver.typeKey);
    return true;
}

bool ProjectMethodBodyModel::analyzeBuiltinLengthMember(ExpressionResult& result, const ExpressionResult& receiver,
                                                        bool typeReceiver, const ast::AstNode* expression,
                                                        std::size_t methodMemberOrdinal, std::size_t scopeOrdinal)
{
    if (!typeReceiver && expression->text() == "Length")
    {
        const std::optional<std::uint64_t> fixedCount = ProjectMemberModel::fixedArrayCount(receiver.typeKey);
        if (fixedCount.has_value())
        {
            result.typeKey = "builtin:int";
            result.valid = true;
            result.assignable = false;
            result.integerConstant = ProjectIntegerConstant{*fixedCount, false};
            coreBindings_.push_back(MethodCoreBinding{MethodCoreOperationKind::FixedArrayLength, expression,
                                                      methodMemberOrdinal, scopeOrdinal, result.typeKey,
                                                      receiver.typeKey, false, std::nullopt, std::nullopt});
            return true;
        }
    }
    if (!typeReceiver && expression->text() == "Length" &&
        (ProjectTypeConversion::isNativeArray(receiver.typeKey) ||
         ProjectTypeConversion::isNativeString(receiver.typeKey) || receiver.typeKey == "string-literal"))
    {
        result.typeKey = "builtin:int";
        result.valid = true;
        result.assignable = false;
        const bool arrayLength = ProjectTypeConversion::isNativeArray(receiver.typeKey);
        coreBindings_.push_back(MethodCoreBinding{
            arrayLength ? MethodCoreOperationKind::ArrayLength : MethodCoreOperationKind::StringLength, expression,
            methodMemberOrdinal, scopeOrdinal, result.typeKey,
            arrayLength ? ProjectTypeConversion::nativeArrayElementType(receiver.typeKey).value_or(std::string{})
                        : "builtin:char",
            false, std::nullopt, std::nullopt});
        return true;
    }
    return false;
}

bool ProjectMethodBodyModel::analyzeBuiltinMember(ExpressionResult& result, const ExpressionResult& receiver,
                                                  bool typeReceiver, const ast::AstNode* expression,
                                                  std::size_t methodMemberOrdinal, std::size_t scopeOrdinal,
                                                  bool allowMethodGroup)
{
    if (analyzeBuiltinLengthMember(result, receiver, typeReceiver, expression, methodMemberOrdinal, scopeOrdinal))
    {
        return true;
    }
    // NS304-T06-F08 / NS304-T07-F02: `it.Current` reads the iterator's item (field 2).
    if (!typeReceiver && expression->text() == "Current")
    {
        auto itemInner = language::iteratorInnerTypeKey(receiver.typeKey);
        if (!itemInner.has_value())
        {
            itemInner = language::asyncIteratorInnerTypeKey(receiver.typeKey);
        }
        if (itemInner.has_value())
        {
            result.typeKey = std::string(*itemInner);
            result.valid = true;
            result.assignable = false;
            coreBindings_.push_back(MethodCoreBinding{MethodCoreOperationKind::IteratorCurrent, expression,
                                                      methodMemberOrdinal, scopeOrdinal, result.typeKey,
                                                      receiver.typeKey, false, std::nullopt, std::nullopt});
            return true;
        }
    }
    const bool asyncIterator = language::asyncIteratorInnerTypeKey(receiver.typeKey).has_value();
    const bool syncIterator = language::iteratorInnerTypeKey(receiver.typeKey).has_value();
    // NS304-T07-F02: `it.MoveNextAsync()` on an async-iterator returns the future of the next demand.
    const bool moveNextAsync = expression->text() == "MoveNextAsync" && asyncIterator;
    // NS304-T06-F08 / NS304-T07-F02: `MoveNext`/`GetEnumerator` are sync-iterator-only; `Drop` is on
    // both (the async-iterator consumes via MoveNextAsync, not a sync MoveNext).
    const bool iteratorMethod =
        moveNextAsync ||
        ((expression->text() == "MoveNext" || expression->text() == "GetEnumerator") && syncIterator) ||
        (expression->text() == "Drop" && (syncIterator || asyncIterator)) ||
        (expression->text() == "Cancel" && asyncIterator);
    if (typeReceiver || !iteratorMethod)
    {
        return false;
    }
    result.methodGroup = true;
    result.methodCandidates.clear();
    result.valid = allowMethodGroup;
    result.receiverSyntax = expression->first();
    result.receiverTypeKey = receiver.typeKey;
    result.receiverTypeOrdinal = receiver.receiverTypeOrdinal;
    result.typeKey = kIteratorFacadeTypeKey;
    recordNameBinding(MethodNameBinding{MethodNameBindingKind::ExplicitObjectMethodGroup,
                                        expression,
                                        methodMemberOrdinal,
                                        scopeOrdinal,
                                        expression->text(),
                                        kIteratorFacadeTypeKey,
                                        std::nullopt,
                                        std::nullopt,
                                        {},
                                        expression->first(),
                                        receiver.typeKey,
                                        receiver.receiverTypeOrdinal,
                                        false});
    return true;
}

bool ProjectMethodBodyModel::analyzeNativeStringFacadeMember(ExpressionResult& result, const ExpressionResult& receiver,
                                                             bool typeReceiver, const ast::AstNode* expression,
                                                             std::size_t methodMemberOrdinal, std::size_t scopeOrdinal,
                                                             diagnostics::DiagnosticEngine& diagnostics,
                                                             bool allowMethodGroup)
{
    // Stage 51: native string and primitive instance syntax is a language-level facade over
    // NativeSharp.Core.String static methods.  The receiver is forwarded as parameter zero;
    // this keeps string itself a native reference type without inventing a CLR-style object.
    if (typeReceiver || nameLookup_ == nullptr || memberModel_ == nullptr)
    {
        return false;
    }
    const bool nativeStringReceiver =
        ProjectTypeConversion::isNativeString(receiver.typeKey) || receiver.typeKey == "string-literal";
    const bool primitiveToStringReceiver =
        expression->text() == "ToString" && (nativeStringReceiver || receiver.typeKey == "builtin:bool" ||
                                             ProjectTypeConversion::isNumeric(receiver.typeKey));
    if (!nativeStringReceiver && !primitiveToStringReceiver)
    {
        return false;
    }
    if (!coreStringTypeOrdinal_.has_value())
    {
        return false;
    }
    std::vector<std::size_t> methods;
    for (const std::size_t candidateOrdinal : memberModel_->findMembers(*coreStringTypeOrdinal_, expression->text()))
    {
        if (candidateOrdinal >= memberModel_->members().size())
        {
            continue;
        }
        const ClassMemberSymbol& candidate = memberModel_->members()[candidateOrdinal];
        if (candidate.kind != ClassMemberKind::Method || !candidate.isStatic || candidate.parameters.empty())
        {
            continue;
        }
        const ProjectImplicitConversion receiverConversion =
            classifyImplicit(receiver.typeKey, candidate.parameters.front().typeKey, receiver.integerConstant);
        if (receiverConversion.exists())
        {
            methods.push_back(candidateOrdinal);
        }
    }
    if (methods.empty())
    {
        return false;
    }
    result.methodGroup = true;
    result.methodCandidates = methods;
    result.valid = allowMethodGroup;
    result.receiverSyntax = expression->first();
    result.receiverTypeKey = receiver.typeKey;
    result.receiverTypeOrdinal.reset();
    result.ownership = receiver.ownership;
    result.ownershipSourceLocalOrdinal = receiver.ownershipSourceLocalOrdinal;
    result.ownershipSourceParameterOrdinal = receiver.ownershipSourceParameterOrdinal;
    result.borrowedLocalOrdinal = receiver.borrowedLocalOrdinal;
    result.integerConstant = receiver.integerConstant;
    recordNameBinding(MethodNameBinding{MethodNameBindingKind::ExplicitObjectMethodGroup, expression,
                                        methodMemberOrdinal, scopeOrdinal, expression->text(),
                                        "<native-string-method-group>", std::nullopt, std::nullopt, methods,
                                        expression->first(), receiver.typeKey, std::nullopt, false});
    if (!allowMethodGroup)
    {
        diagnostics.report(diagnostics::DiagnosticId::InvalidOperand, diagnostics::DiagnosticSeverity::Error,
                           expression->range(),
                           "NativeSharp.Core.String instance facade member '" + expression->text() +
                               "' can only be used as a call target");
    }
    return true;
}

void ProjectMethodBodyModel::collectExtensionMemberCandidates(std::vector<std::size_t>& methods,
                                                              const ExpressionResult& receiver, bool typeReceiver,
                                                              const NamespaceFunctionReferenceBinding& extension)
{
    // X2: a call with explicit template arguments takes only the specialization Clang chose. / Una llamada con
    //     argumentos de plantilla explicitos toma solo la especializacion que eligio Clang.
    const std::string* selection = namespaceFunctionModel_ != nullptr
                                       ? namespaceFunctionModel_->cppMemberTemplateSelection(extension.calleeSyntax)
                                       : nullptr;
    for (const std::size_t functionOrdinal : extension.candidateFunctionOrdinals)
    {
        if (functionOrdinal >= namespaceCallableAdapters().size())
        {
            continue;
        }
        if (selection != nullptr && (functionOrdinal >= namespaceFunctionModel_->functions().size() ||
                                     namespaceFunctionModel_->functions()[functionOrdinal].cppClangUsr != *selection))
        {
            continue;
        }
        const ClassMemberSymbol& candidate = namespaceCallableAdapters()[functionOrdinal];
        // X2: a static C++ member function template specialization extends its own record only. / Una
        //     especializacion estatica de plantilla miembro C++ solo extiende su propio record.
        if (namespaceFunctionModel_ != nullptr && functionOrdinal < namespaceFunctionModel_->functions().size() &&
            namespaceFunctionModel_->functions()[functionOrdinal].cppMemberTemplateOwnerUsr)
        {
            const auto ordinal = typeReceiver && nameLookup_ != nullptr && receiver.typeKey.starts_with("type:")
                                     ? nameLookup_->typeOrdinalForIdentity(std::string_view(receiver.typeKey).substr(5))
                                     : std::nullopt;
            const auto* imported = ordinal ? nameLookup_->cppImportedType(*ordinal) : nullptr;
            if (imported != nullptr &&
                imported->clangUsr == namespaceFunctionModel_->functions()[functionOrdinal].cppMemberTemplateOwnerUsr)
            {
                methods.push_back(namespaceCallableBase_ + functionOrdinal);
            }
            continue;
        }
        if (candidate.parameters.empty())
        {
            // NS304-T08-F03: a static extension member (no receiver) is reachable via T.Miembro().
            if (typeReceiver)
            {
                methods.push_back(namespaceCallableBase_ + functionOrdinal);
            }
            continue;
        }
        if (typeReceiver)
        {
            continue;
        }
        const MethodParameterSymbol& receiverParameter = candidate.parameters.front();
        const std::string& receiverTarget = receiverParameter.passKind == ParameterPassKind::Value
                                                ? receiverParameter.typeKey
                                                : receiverParameter.pointeeTypeKey;
        ProjectImplicitConversion receiverConversion =
            classifyImplicit(receiver.typeKey, receiverTarget, receiver.integerConstant);
        // A C++ member-template extension declared in a public base receives
        // the address of the base subobject, just like an inherited method.
        if (!receiverConversion.exists() && namespaceFunctionModel_ != nullptr &&
            functionOrdinal < namespaceFunctionModel_->functions().size() &&
            namespaceFunctionModel_->functions()[functionOrdinal].cppMemberTemplate &&
            receiverParameter.passKind != ParameterPassKind::Value && receiver.addressable)
        {
            receiverConversion = classifyImplicit(receiver.typeKey + "*", receiverTarget + "*");
        }
        if (!receiverConversion.exists())
        {
            continue;
        }
        const ParameterPassKind pass = receiverParameter.passKind;
        if (pass != ParameterPassKind::Value && receiverConversion.kind != ProjectConversionKind::Identity &&
            receiverConversion.kind != ProjectConversionKind::CppPointerUpcast)
        {
            continue;
        }
        if (pass != ParameterPassKind::Value && !receiver.addressable)
        {
            continue;
        }
        if (pass == ParameterPassKind::Ref && receiver.readonlyReceiver)
        {
            continue;
        }
        methods.push_back(namespaceCallableBase_ + functionOrdinal);
    }
}

bool ProjectMethodBodyModel::bindExtensionMember(ExpressionResult& result, const ExpressionResult& receiver,
                                                 bool typeReceiver, const ast::AstNode* expression,
                                                 std::size_t methodMemberOrdinal, std::size_t scopeOrdinal,
                                                 diagnostics::DiagnosticEngine& diagnostics, bool allowMethodGroup)
{
    if (namespaceFunctionModel_ == nullptr)
    {
        return false;
    }
    const NamespaceFunctionReferenceBinding* extension = namespaceFunctionModel_->extensionBinding(expression);
    if (extension == nullptr)
    {
        return false;
    }
    std::vector<std::size_t> methods;
    collectExtensionMemberCandidates(methods, receiver, typeReceiver, *extension);
    // EN: X2. A call that reaches C++ member function template specializations but has none deduced for it yet
    //     asks Clang for its own (another round), as an unknown member does.
    // ES: X2. Una llamada que alcanza especializaciones de plantilla miembro C++ pero aun no tiene la suya pide a
    //     Clang la propia (otra ronda), como un miembro desconocido.
    if (namespaceFunctionModel_->cppMemberTemplateSelection(expression) == nullptr && nameLookup_ != nullptr &&
        std::any_of(extension->candidateFunctionOrdinals.begin(), extension->candidateFunctionOrdinals.end(),
                    [&](std::size_t ordinal)
                    {
                        return ordinal < namespaceFunctionModel_->functions().size() &&
                               namespaceFunctionModel_->functions()[ordinal].cppMemberTemplate;
                    }) &&
        receiver.typeKey.starts_with("type:"))
    {
        std::string_view identity = std::string_view(receiver.typeKey).substr(5);
        while (identity.ends_with('*'))
        {
            identity.remove_suffix(1);
        }
        const auto ordinal = nameLookup_->typeOrdinalForIdentity(identity);
        const auto* imported = ordinal ? nameLookup_->cppImportedType(*ordinal) : nullptr;
        if (imported != nullptr && imported->origin == CppImportedTypeOrigin::CppRecord && imported->clangUsr)
        {
            pendingCppMemberTemplate_ =
                PendingCppMemberTemplate{expression, nameLookup_->namedTypes()[*ordinal].projectOrdinal,
                                         "@member:" + *imported->clangUsr + "::" + expression->text()};
        }
    }
    if (methods.empty())
    {
        return false;
    }
    // NS304-T08-F03: a static extension member is a plain static method group (no receiver).
    if (typeReceiver)
    {
        result.valid = allowMethodGroup;
        result.methodGroup = true;
        result.methodCandidates = methods;
        result.typeKey = "<method-group>";
        recordNameBinding(MethodNameBinding{MethodNameBindingKind::StaticMethodGroup, expression, methodMemberOrdinal,
                                            scopeOrdinal, expression->text(), "<method-group>", std::nullopt,
                                            std::nullopt, methods, nullptr, std::string{}, std::optional<std::size_t>{},
                                            false});
        if (!allowMethodGroup)
        {
            diagnostics.report(
                diagnostics::DiagnosticId::InvalidOperand, diagnostics::DiagnosticSeverity::Error, expression->range(),
                "static extension member '" + expression->text() + "' can only be used as a call target");
        }
        return true;
    }
    result = receiver;
    result.typeKey = "<extension-method-group>";
    result.valid = allowMethodGroup;
    result.methodGroup = true;
    result.extensionMethodGroup = true;
    result.methodCandidates = methods;
    result.receiverSyntax = expression->first();
    result.receiverTypeKey = receiver.typeKey;
    result.receiverTypeOrdinal = receiver.receiverTypeOrdinal;
    result.assignable = false;
    // NS304-T08-F02: auto-invoca el getter ANTES de registrar el method group, para que el HIR
    // vea la llamada (no un method-group que solo vale como call target).
    if (!allowMethodGroup && methods.size() == 1U)
    {
        const std::size_t functionOrdinal = methods.front() - namespaceCallableBase_;
        if (functionOrdinal < namespaceCallableAdapters().size() &&
            namespaceCallableAdapters()[functionOrdinal].parameters.size() == 1U)
        {
            result = analyzeNamespaceFunctionCall(expression, *extension, methodMemberOrdinal, scopeOrdinal,
                                                  diagnostics, &result);
            return true;
        }
    }
    recordNameBinding(MethodNameBinding{MethodNameBindingKind::ExplicitObjectMethodGroup, expression,
                                        methodMemberOrdinal, scopeOrdinal, expression->text(),
                                        "<extension-method-group>", std::nullopt, std::nullopt, methods,
                                        expression->first(), receiver.typeKey, receiver.receiverTypeOrdinal, false});
    if (!allowMethodGroup)
    {
        diagnostics.report(diagnostics::DiagnosticId::InvalidOperand, diagnostics::DiagnosticSeverity::Error,
                           expression->range(),
                           "extension method group '" + expression->text() + "' can only be used as a call target");
    }
    return true;
}

bool ProjectMethodBodyModel::validateMemberReceiverType(ExpressionResult& result, const ExpressionResult& receiver,
                                                        bool typeReceiver, const ast::AstNode* expression,
                                                        std::size_t methodMemberOrdinal, std::size_t scopeOrdinal,
                                                        diagnostics::DiagnosticEngine& diagnostics,
                                                        bool allowMethodGroup)
{
    const std::optional<std::size_t> receiverType = receiver.receiverTypeOrdinal;
    const bool receiverIsStruct = receiverType.has_value() && nameLookup_ != nullptr &&
                                  *receiverType < nameLookup_->namedTypes().size() &&
                                  nameLookup_->namedTypes()[*receiverType].kind == NamedTypeDeclarationKind::Struct;
    // Stage 51.x: an enum type reference is only ever a *static* receiver (`Enum.Member`) --
    // there is no such thing as an enum instance flowing through this expression evaluator, so
    // this is safe to allow alongside class/struct/interface without widening instance-member
    // access to enums.
    const bool receiverIsEnum = typeReceiver && receiverType.has_value() && nameLookup_ != nullptr &&
                                *receiverType < nameLookup_->namedTypes().size() &&
                                nameLookup_->namedTypes()[*receiverType].kind == NamedTypeDeclarationKind::Enum;
    // ID 129. Un VALOR de enum, no la referencia al tipo. `receiverIsEnum` de arriba es
    // `Color.Rojo` -- el tipo como receptor estatico; esto es `c.ToString()` con `c` un valor.
    const bool receiverIsEnumValue = !typeReceiver && receiverType.has_value() && nameLookup_ != nullptr &&
                                     *receiverType < nameLookup_->namedTypes().size() &&
                                     nameLookup_->namedTypes()[*receiverType].kind == NamedTypeDeclarationKind::Enum;
    if (receiverType.has_value() &&
        (inheritanceModel_->isClass(*receiverType) || receiverIsStruct || receiverIsEnum || receiverIsEnumValue ||
         (interfaceModel_ != nullptr && interfaceModel_->isInterface(*receiverType))))
    {
        return true;
    }
    if (bindExtensionMember(result, receiver, typeReceiver, expression, methodMemberOrdinal, scopeOrdinal, diagnostics,
                            allowMethodGroup))
    {
        return false;
    }
    if (!typeReceiver && namespaceFunctionModel_ != nullptr &&
        namespaceFunctionModel_->extensionBinding(expression) != nullptr)
    {
        diagnostics.report(
            diagnostics::DiagnosticId::UnknownMember, diagnostics::DiagnosticSeverity::Error, expression->range(),
            "receiver/type '" + receiver.typeKey + "' has no compatible member named '" + expression->text() + "'");
        return false;
    }
    diagnostics.report(diagnostics::DiagnosticId::InvalidMemberAccess, diagnostics::DiagnosticSeverity::Error,
                       expression->range(),
                       "member access requires a class/interface reference, struct value, or enum type "
                       "receiver; receiver has type '" +
                           receiver.typeKey + "'");
    return false;
}

bool ProjectMethodBodyModel::memberAccessibleFromCallable(const ClassMemberSymbol& member,
                                                          std::size_t methodMemberOrdinal,
                                                          std::optional<std::size_t> receiverTypeOrdinal) const
{
    const ClassMemberSymbol* caller = methodSymbol(methodMemberOrdinal);
    if (caller == nullptr || nameLookup_ == nullptr || inheritanceModel_ == nullptr)
    {
        return false;
    }
    if (caller->declaringTypeOrdinal < nameLookup_->namedTypes().size())
    {
        if (ProjectMemberAccessibility::isAccessible(member, caller->declaringTypeOrdinal, receiverTypeOrdinal,
                                                     *nameLookup_, *inheritanceModel_))
        {
            return true;
        }
        // X3a: a NativeSharp class deriving from a C++ class has protected access to its C++ base's members.
        if (member.accessibility == ClassMemberAccessibility::Protected && member.isCppExternal &&
            memberModel_ != nullptr)
        {
            bool derivesFromCppBase = false;
            std::optional<std::size_t> current = caller->declaringTypeOrdinal;
            while (current.has_value() && !derivesFromCppBase)
            {
                for (const std::size_t ordinal : memberModel_->membersOfType(*current))
                {
                    if (ordinal >= memberModel_->members().size())
                    {
                        continue;
                    }
                    const ClassMemberSymbol& field = memberModel_->members()[ordinal];
                    if (field.kind == ClassMemberKind::Field && field.name == "__nsc_cpp_interface_vptr" &&
                        field.cppInterfaceTypeOrdinal == member.declaringTypeOrdinal)
                    {
                        derivesFromCppBase = true;
                        break;
                    }
                }
                current = inheritanceModel_->baseTypeOrdinal(*current);
            }
            if (derivesFromCppBase)
            {
                if (!receiverTypeOrdinal.has_value())
                {
                    return true;
                }
                return *receiverTypeOrdinal == caller->declaringTypeOrdinal ||
                       inheritanceModel_->isDerivedFrom(*receiverTypeOrdinal, caller->declaringTypeOrdinal) ||
                       *receiverTypeOrdinal == member.declaringTypeOrdinal;
            }
        }
        return false;
    }
    // Namespace callables have no declaring type. Their project is carried by
    // the namespace function itself; it must not confer private/protected access.
    if (member.accessibility == ClassMemberAccessibility::Public)
    {
        return true;
    }
    if (member.accessibility != ClassMemberAccessibility::Internal || namespaceFunctionModel_ == nullptr ||
        methodMemberOrdinal < namespaceCallableBase_ || member.declaringTypeOrdinal >= nameLookup_->namedTypes().size())
    {
        return false;
    }
    const std::size_t functionOrdinal = methodMemberOrdinal - namespaceCallableBase_;
    if (functionOrdinal >= namespaceFunctionModel_->functions().size())
    {
        return false;
    }
    return namespaceFunctionModel_->functions()[functionOrdinal].projectOrdinal ==
           nameLookup_->namedTypes()[member.declaringTypeOrdinal].projectOrdinal;
}

void ProjectMethodBodyModel::collectAccessibleMemberCandidates(
    std::vector<std::size_t>& fields, std::vector<std::size_t>& events, std::vector<std::size_t>& methods,
    std::vector<std::size_t>& inaccessibleCppMethods, bool& inaccessibleFound, const ExpressionResult& receiver,
    bool typeReceiver, std::size_t receiverType, std::size_t accessingTypeOrdinal, std::size_t methodMemberOrdinal,
    std::string_view memberName) const
{
    for (const std::size_t candidate : memberCandidatesForType(receiverType, memberName))
    {
        if (candidate >= memberModel_->members().size())
        {
            continue;
        }
        const ClassMemberSymbol& member = memberModel_->members()[candidate];
        if (member.kind == ClassMemberKind::Constructor || member.kind == ClassMemberKind::Destructor)
        {
            continue;
        }
        if ((typeReceiver && !member.isStatic) || (!typeReceiver && member.isStatic))
        {
            continue;
        }
        const std::size_t protectedReceiverType = receiver.baseReceiver ? accessingTypeOrdinal : receiverType;
        const bool interfaceReceiver = interfaceModel_ != nullptr && interfaceModel_->isInterface(receiverType);
        if ((!interfaceReceiver && !memberAccessibleFromCallable(member, methodMemberOrdinal, protectedReceiverType)) ||
            (interfaceReceiver && member.accessibility != ClassMemberAccessibility::Public))
        {
            inaccessibleFound = true;
            if (member.kind == ClassMemberKind::Method && member.isCppExternal)
            {
                inaccessibleCppMethods.push_back(candidate);
            }
            continue;
        }
        if (member.kind == ClassMemberKind::Field)
        {
            fields.push_back(candidate);
        }
        else if (member.kind == ClassMemberKind::Event)
        {
            events.push_back(candidate);
        }
        else if (member.kind == ClassMemberKind::Method)
        {
            methods.push_back(candidate);
        }
    }
}

// A generated field access is identified by its declaration, not by name
// lookup on the receiver, which could select a hiding field in a derived type.
bool ProjectMethodBodyModel::resolveStaticFieldSelection(std::vector<std::size_t>& fields,
                                                         const ast::AstNode* expression, bool typeReceiver,
                                                         std::size_t receiverType, std::size_t methodMemberOrdinal,
                                                         diagnostics::DiagnosticEngine& diagnostics) const
{
    const StaticFieldAccessSelection* selection = genericModel_->staticFieldAccessSelection(expression);
    const std::optional<std::size_t> owner = nameLookup_->typeOrdinalForIdentity(selection->declaringTypeIdentity);
    if (!typeReceiver && owner.has_value() &&
        (receiverType == *owner || inheritanceModel_->isDerivedFrom(receiverType, *owner)))
    {
        for (const std::size_t ordinal : memberModel_->membersOfType(*owner))
        {
            if (ordinal >= memberModel_->members().size())
            {
                continue;
            }
            const ClassMemberSymbol& field = memberModel_->members()[ordinal];
            if (field.syntax != selection->fieldDeclaration || field.kind != ClassMemberKind::Field || field.isStatic ||
                field.isCompilerGenerated || field.name != expression->text())
            {
                continue;
            }
            if (memberAccessibleFromCallable(field, methodMemberOrdinal, receiverType))
            {
                fields.push_back(ordinal);
                return true;
            }
            break;
        }
    }
    diagnostics.report(diagnostics::DiagnosticId::InvalidMemberAccess, diagnostics::DiagnosticSeverity::Error,
                       expression->range(),
                       "static field selection does not match an accessible field on this receiver");
    return false;
}

// Compares the whole provisional list with the semantic model. This check is
// required even when a loop uses only field names or types and never Get().
bool ProjectMethodBodyModel::validateStaticFieldIteration(const ast::AstNode* statement,
                                                          std::size_t methodMemberOrdinal,
                                                          diagnostics::DiagnosticEngine& diagnostics) const
{
    const StaticFieldIterationSelection* selection =
        genericModel_ != nullptr ? genericModel_->staticFieldIterationSelection(statement) : nullptr;
    const ClassMemberSymbol* caller = methodSymbol(methodMemberOrdinal);
    const std::optional<std::size_t> type = nameLookup_ != nullptr && statement != nullptr
                                                ? nameLookup_->resolvedTypeOrdinal(statement->typeSyntax())
                                                : std::nullopt;
    if (selection != nullptr && caller != nullptr && type.has_value() && memberModel_ != nullptr &&
        inheritanceModel_ != nullptr && *type < nameLookup_->namedTypes().size() &&
        nameLookup_->namedTypes()[*type].identity.key() == selection->queriedTypeIdentity)
    {
        std::vector<std::size_t> hierarchy;
        std::optional<std::size_t> current = *type;
        while (current.has_value() && hierarchy.size() < nameLookup_->namedTypes().size())
        {
            hierarchy.push_back(*current);
            current = inheritanceModel_->baseTypeOrdinal(*current);
        }
        if (!current.has_value())
        {
            std::size_t selected = 0;
            bool matches = true;
            for (auto part = hierarchy.rbegin(); part != hierarchy.rend() && matches; ++part)
            {
                for (const std::size_t ordinal : memberModel_->membersOfType(*part))
                {
                    if (ordinal >= memberModel_->members().size())
                    {
                        matches = false;
                        break;
                    }
                    const ClassMemberSymbol& member = memberModel_->members()[ordinal];
                    if (member.kind != ClassMemberKind::Field || member.isStatic || member.isCompilerGenerated ||
                        !memberAccessibleFromCallable(member, methodMemberOrdinal, std::nullopt))
                    {
                        continue;
                    }
                    if (selected >= selection->fields.size() ||
                        selection->fields[selected].fieldDeclaration != member.syntax ||
                        selection->fields[selected].declaringTypeIdentity !=
                            nameLookup_->namedTypes()[*part].identity.key())
                    {
                        matches = false;
                        break;
                    }
                    ++selected;
                }
            }
            if (matches && selected == selection->fields.size())
            {
                return true;
            }
        }
    }
    diagnostics.report(diagnostics::DiagnosticId::InvalidMemberAccess, diagnostics::DiagnosticSeverity::Error,
                       statement->range(),
                       "static field iteration selection does not match the accessible semantic fields");
    return false;
}

bool ProjectMethodBodyModel::rejectIncompleteMemberReceiver(const ast::AstNode* expression,
                                                            const std::vector<std::size_t>& fields, bool typeReceiver,
                                                            std::size_t scopeOrdinal,
                                                            diagnostics::DiagnosticEngine& diagnostics) const
{
    if (typeReceiver || !fields.empty())
    {
        return false;
    }
    const std::optional<std::string> receiverPlace = partialMovePlaceKey(expression->first(), scopeOrdinal);
    if (!receiverPlace.has_value() ||
        (!placeHasMovedDescendant(*receiverPlace) && !placeHasMaybeMovedDescendant(*receiverPlace)))
    {
        return false;
    }
    diagnostics.report(diagnostics::DiagnosticId::NS3020InvalidValueCategory, diagnostics::DiagnosticSeverity::Error,
                       expression->range(),
                       "member invocation/access requires complete value '" + *receiverPlace +
                           "', but one of its fields was moved");
    return true;
}

bool ProjectMethodBodyModel::analyzeEventMember(ExpressionResult& result, const ExpressionResult& receiver,
                                                const ast::AstNode* expression, const std::vector<std::size_t>& events,
                                                bool typeReceiver, std::size_t receiverType,
                                                std::size_t methodMemberOrdinal, std::size_t scopeOrdinal,
                                                diagnostics::DiagnosticEngine& diagnostics, bool allowEvent)
{
    if (events.empty())
    {
        return false;
    }
    const std::size_t eventOrdinal = events.front();
    const ClassMemberSymbol& event = memberModel_->members()[eventOrdinal];
    result.typeKey = event.declaredTypeKey;
    result.valid = allowEvent;
    result.assignable = false;
    result.eventMemberOrdinal = eventOrdinal;
    result.readonlyReceiver = receiver.readonlyReceiver;
    result.receiverSyntax = typeReceiver ? nullptr : expression->first();
    result.receiverTypeKey = typeReceiver ? "" : receiver.typeKey;
    result.receiverTypeOrdinal = typeReceiver ? std::nullopt : std::optional<std::size_t>(receiverType);
    result.baseReceiver = receiver.baseReceiver;
    const MethodNameBindingKind eventBindingKind = typeReceiver ? MethodNameBindingKind::StaticEvent
                                                   : expression->first()->kind() == ast::AstNodeKind::ThisExpression
                                                       ? MethodNameBindingKind::ExplicitThisEvent
                                                       : MethodNameBindingKind::ExplicitObjectEvent;
    recordNameBinding(MethodNameBinding{
        eventBindingKind, expression, methodMemberOrdinal, scopeOrdinal, expression->text(), result.typeKey,
        std::nullopt, std::nullopt, events, typeReceiver ? nullptr : expression->first(),
        typeReceiver ? "" : receiver.typeKey, typeReceiver ? std::nullopt : std::optional<std::size_t>(receiverType),
        receiver.baseReceiver});
    if (!allowEvent)
    {
        diagnostics.report(diagnostics::DiagnosticId::InvalidOperand, diagnostics::DiagnosticSeverity::Error,
                           expression->range(),
                           "event '" + expression->text() +
                               "' may only be used with +=, -=, or invocation "
                               "from within its declaring type in Stage 42");
    }
    return true;
}

bool ProjectMethodBodyModel::validateFieldMemberMoveState(ExpressionResult& result, const ast::AstNode* expression,
                                                          bool isProjectionReceiver, std::size_t scopeOrdinal,
                                                          diagnostics::DiagnosticEngine& diagnostics) const
{
    const std::optional<std::string> place = partialMovePlaceKey(expression, scopeOrdinal);
    const bool assignmentWrite = expression == definiteAssignmentWriteTarget_ || expression == activeUnionWriteTarget_;
    if (!place.has_value() || assignmentWrite || partialMoveSourceDepth_ != 0)
    {
        return true;
    }
    const bool unavailable =
        placeOrAncestorIsPartiallyMoved(*place) || placeOrAncestorIsMaybePartiallyMoved(*place) ||
        (!isProjectionReceiver && (placeHasMovedDescendant(*place) || placeHasMaybeMovedDescendant(*place)));
    if (!unavailable)
    {
        return true;
    }
    diagnostics.report(diagnostics::DiagnosticId::NS3020InvalidValueCategory, diagnostics::DiagnosticSeverity::Error,
                       expression->range(), "use of moved or possibly moved field path '" + *place + "'");
    result.valid = false;
    return false;
}

bool ProjectMethodBodyModel::analyzeFieldMember(ExpressionResult& result, const ExpressionResult& receiver,
                                                const ast::AstNode* expression, const std::vector<std::size_t>& fields,
                                                bool typeReceiver, bool isProjectionReceiver, std::size_t receiverType,
                                                std::size_t methodMemberOrdinal, std::size_t scopeOrdinal,
                                                diagnostics::DiagnosticEngine& diagnostics)
{
    if (fields.empty())
    {
        return false;
    }
    const ClassMemberSymbol& field = memberModel_->members()[fields.front()];
    if (!typeReceiver && receiver.cppAtomicRecordStorage)
    {
        // EN: T08-D07. As in C, a member of an `_Atomic` record is not accessed in place: the whole value is
        //     loaded or stored atomically. / ES: T08-D07. Como en C, un miembro de un record `_Atomic` no se
        //     accede en su sitio: el valor entero se lee o se escribe de forma atomica.
        diagnostics.report(diagnostics::DiagnosticId::InvalidMemberAccess, diagnostics::DiagnosticSeverity::Error,
                           expression->range(),
                           "cannot access member '" + expression->text() +
                               "' of C atomic record storage; copy the whole "
                               "value into a local first");
        result.valid = false;
        return true;
    }
    result.typeKey = field.declaredTypeKey;
    result.valid = true;
    result.assignmentMemberOrdinal = fields.front();
    if (!validateFieldMemberMoveState(result, expression, isProjectionReceiver, scopeOrdinal, diagnostics))
    {
        return true;
    }
    if (!typeReceiver && aggregateRequiresActiveMember(receiver.typeKey))
    {
        std::optional<std::size_t> storageKey;
        if (expression->first()->kind() == ast::AstNodeKind::IdentifierExpression)
        {
            const std::optional<ScopeName> storage = lookupScopeName(scopeOrdinal, expression->first()->text());
            if (storage.has_value() &&
                (storage->kind == ScopeNameKind::Local || storage->kind == ScopeNameKind::Parameter))
            {
                storageKey = storage->semanticOrdinal * 2U + (storage->kind == ScopeNameKind::Parameter ? 1U : 0U);
            }
        }
        const bool writing = expression == activeUnionWriteTarget_;
        const bool activeMemberProven = storageKey.has_value() && activeUnionMembers_.contains(*storageKey) &&
                                        activeUnionMembers_.at(*storageKey) == fields.front();
        static_cast<void>(writing);
        static_cast<void>(activeMemberProven);
    }
    const bool readonlyOnThis = field.isReadonly && !typeReceiver &&
                                expression->first()->kind() == ast::AstNodeKind::ThisExpression &&
                                readonlyFieldAssignable(field, methodMemberOrdinal);
    result.assignable = !receiver.readonlyReceiver && !field.isConst && (!field.isReadonly || readonlyOnThis);
    // C++ qualified storage cannot be exposed through an unqualified pointer until
    // the pointer type carries the field's const/volatile contract.
    result.volatileStorage = receiver.volatileStorage || (field.isCppExternal && field.isVolatile);
    std::string alignedElementKey = field.declaredTypeKey;
    if (const auto element = ProjectMemberModel::flexibleArrayElementTypeKey(alignedElementKey))
    {
        alignedElementKey = *element;
    }
    while (const auto element = ProjectMemberModel::fixedArrayElementTypeKey(alignedElementKey))
    {
        alignedElementKey = *element;
    }
    std::uint64_t naturalScalarAlignment = 0;
    if (alignedElementKey == "builtin:short" || alignedElementKey == "builtin:ushort")
    {
        naturalScalarAlignment = 2;
    }
    else if (alignedElementKey == "builtin:int" || alignedElementKey == "builtin:uint" ||
             alignedElementKey == "builtin:float")
    {
        naturalScalarAlignment = 4;
    }
    else if (alignedElementKey == "builtin:long" || alignedElementKey == "builtin:ulong" ||
             alignedElementKey == "builtin:double")
    {
        naturalScalarAlignment = 8;
    }
    else if (alignedElementKey.ends_with('*'))
    {
        naturalScalarAlignment = 8;
    }
    else if (field.isCppExternal && nameLookup_ && alignedElementKey.starts_with("type:"))
    {
        const auto ordinal = namedTypeOrdinalForTypeKey(alignedElementKey);
        const auto* imported = ordinal ? nameLookup_->cppImportedType(*ordinal) : nullptr;
        if (imported && imported->objectLayout)
        {
            naturalScalarAlignment = imported->objectLayout->alignmentBytes;
        }
    }
    const bool unalignedImportedField = field.isCppExternal && field.explicitFieldAlignment &&
                                        naturalScalarAlignment != 0 &&
                                        *field.explicitFieldAlignment < naturalScalarAlignment;
    const bool unaddressableValueReceiver = field.isCppExternal && !typeReceiver &&
                                            !ProjectTypeConversion::isPointer(receiver.typeKey) &&
                                            !isReferenceTypeKey(receiver.typeKey) && !receiver.addressable &&
                                            !receiver.readonlyReceiver && !receiver.volatileStorage;
    // EN: T08-D06. As in C, `&` of a member of `const` C storage (or of a `const` member) is a pointer to
    //     constant data: analyzeAddressOf marks the pointee readonly. A member that is itself a pointer to
    //     `const` would need a nested qualifier and stays unaddressable.
    // ES: T08-D06. Como en C, `&` de un miembro de almacenamiento C `const` (o de un miembro `const`) es un
    //     puntero a dato constante: analyzeAddressOf marca el dato apuntado como de solo lectura. Un miembro
    //     que ya es puntero a `const` necesitaria un calificador anidado y sigue sin direccion.
    // T19-038: `&h.p` of a C `_Atomic T*` field would be a nested qualified pointer. / `&h.p` de un campo C
    //     `_Atomic T*` seria un puntero calificado anidado.
    // C1-02: a pointer to volatile data has an address since pointer levels are qualified. / Un puntero a dato
    //     volatile tiene direccion desde que los niveles se califican.
    result.addressable = !field.isBitField && !result.volatileStorage &&
                         !(field.isCppExternal && field.cppDeclaredPointerPointeeAtomic) &&
                         field.cppArrayElementStrides.empty() && !unalignedImportedField &&
                         !unaddressableValueReceiver &&
                         !(field.isCppExternal && (field.isReadonly || receiver.readonlyReceiver) &&
                           field.declaredPointerPointeeReadonly);
    result.readonlyReceiver = receiver.readonlyReceiver || field.isReadonly;
    const NamedTypeDeclaration* fieldType =
        receiver.readonlyBorrowedObject ? namedTypeForTypeKey(result.typeKey) : nullptr;
    result.readonlyBorrowedObject =
        !field.isStatic && receiver.readonlyBorrowedObject &&
        (isReferenceTypeKey(result.typeKey) || ProjectTypeConversion::isNativeArray(result.typeKey) ||
         (fieldType != nullptr && fieldType->kind == NamedTypeDeclarationKind::Struct));
    if (result.readonlyBorrowedObject)
    {
        result.ownership = sema::OwnershipKind::Borrowed;
        result.objectLifetimeOwnership = sema::OwnershipKind::Borrowed;
        result.storageOwnership = sema::OwnershipKind::Borrowed;
        result.ownershipSourceLocalOrdinal = receiver.ownershipSourceLocalOrdinal;
        result.ownershipSourceParameterOrdinal = receiver.ownershipSourceParameterOrdinal;
        result.borrowedLocalOrdinal = receiver.borrowedLocalOrdinal;
    }
    result.cppFlexibleArrayMember =
        field.isCppExternal && ProjectMemberModel::flexibleArrayElementTypeKey(field.declaredTypeKey).has_value();
    result.cppFlexibleArrayDecaySafe = result.cppFlexibleArrayMember && !field.isBitField && !unalignedImportedField &&
                                       !unaddressableValueReceiver && !field.declaredPointerPointeeReadonly &&
                                       !field.declaredPointerPointeeVolatile;
    result.pointerPointeeReadonly =
        field.declaredPointerPointeeReadonly || (result.cppFlexibleArrayMember && result.readonlyReceiver);
    result.pointerPointeeVolatile =
        field.declaredPointerPointeeVolatile || (result.cppFlexibleArrayMember && result.volatileStorage);
    // T19-038: a C `_Atomic T*` field points to atomic data. / Un campo C `_Atomic T*` apunta a dato atomico.
    result.cppPointerPointeeAtomic = field.isCppExternal && field.cppDeclaredPointerPointeeAtomic;
    // C1-02: the qualifiers of the field's intermediate pointer levels. / Los calificadores de sus niveles.
    result.pointerLevelQualifiers = field.declaredPointerLevelQualifiers;
    // C3-04: a C `_Atomic T` field is atomic storage, without ref/in/out. / Un campo C `_Atomic T` es
    //     almacenamiento atomico, sin ref/in/out.
    if (field.cppAtomicStorage)
    {
        result.cppAtomicStorage = true;
        result.addressable = false;
    }
    result.pointerNullable = field.declaredPointerNullable;
    result.pointerHasProvenance = field.declaredPointerHasProvenance;
    result.pointerKnownAlignment = field.declaredPointerKnownAlignment;
    if (result.cppFlexibleArrayDecaySafe)
    {
        result.pointerKnownAlignment = method_body_detail::cppFlexiblePointerKnownAlignment(
            ProjectTypeConversion::isPointer(receiver.typeKey), receiver.pointerKnownAlignment,
            field.explicitFieldAlignment, field.explicitFieldOffset);
    }
    result.pointerAddressSpace = field.declaredPointerAddressSpace;
    // EN: T08-D13. C volatile storage reached through a member starts the C contract with the record's volatile
    //     mode and the alignment the direct access assumes. A volatile flexible member that decays (it is not
    //     packed nor under-aligned) has the field's alignment, as C assumes for a record pointer and as the direct
    //     access `v->items[i]` uses; `pointerKnownAlignment` keeps the alignment proven by the receiver. A pointer
    //     to volatile scalars (or an array of them) carries C's natural alignment of the pointee.
    // ES: T08-D13. El almacenamiento C volatile alcanzado por un miembro inicia el contrato C con el modo volatile
    //     del record y la alineacion que supone el acceso directo. Un miembro flexible volatile que decae (no esta
    //     empaquetado ni subalineado) tiene la alineacion del campo, la que C supone para un puntero a record y la
    //     que usa el acceso directo `v->items[i]`; `pointerKnownAlignment` conserva la demostrada por el receptor.
    //     Un puntero a escalares volatile (o un arreglo de ellos) lleva la alineacion natural del apuntado que
    //     supone C.
    // EN: T08-D11/D12. A C/C++ record field is a C operand for the integer divergence diagnostic.
    // ES: T08-D11/D12. Un campo de record C/C++ es operando C para el diagnostico de divergencia entera.
    result.cppCOrigin = field.isCppExternal;
    if (field.isCppExternal && !field.isBitField)
    {
        if (result.cppFlexibleArrayMember && result.volatileStorage)
        {
            result.cppVolatilePointeeMicrosoft = field.cppMicrosoftVolatileSemantics;
            std::size_t assumed = 0;
            if (result.cppFlexibleArrayDecaySafe)
            {
                const auto element = ProjectMemberModel::flexibleArrayElementTypeKey(field.declaredTypeKey);
                assumed = field.explicitFieldAlignment ? static_cast<std::size_t>(*field.explicitFieldAlignment)
                          : element                    ? method_body_detail::cVolatilePointeeScalarWidth(*element + "*")
                                                       : 0;
            }
            result.cppVolatilePointeeAlignment = assumed;
        }
        else if (field.declaredPointerPointeeVolatile)
        {
            if (const std::size_t width = method_body_detail::cVolatilePointeeScalarWidth(field.declaredTypeKey))
            {
                result.cppVolatilePointeeContract = true;
                result.cppVolatilePointeeMicrosoft = field.cppMicrosoftVolatileSemantics;
                result.cppVolatilePointeeAlignment = width;
            }
        }
    }
    result.receiverSyntax = typeReceiver ? nullptr : expression->first();
    result.receiverTypeKey = typeReceiver ? "" : receiver.typeKey;
    result.receiverTypeOrdinal = typeReceiver ? std::nullopt : std::optional<std::size_t>(receiverType);
    result.baseReceiver = receiver.baseReceiver;
    const MethodNameBindingKind fieldBindingKind = typeReceiver            ? MethodNameBindingKind::StaticField
                                                   : receiver.baseReceiver ? MethodNameBindingKind::ExplicitBaseField
                                                   : expression->first()->kind() == ast::AstNodeKind::ThisExpression
                                                       ? MethodNameBindingKind::ExplicitThisField
                                                       : MethodNameBindingKind::ExplicitObjectField;
    recordNameBinding(MethodNameBinding{
        fieldBindingKind, expression, methodMemberOrdinal, scopeOrdinal, expression->text(), result.typeKey,
        std::nullopt, std::nullopt, fields, typeReceiver ? nullptr : expression->first(),
        typeReceiver ? "" : receiver.typeKey, typeReceiver ? std::nullopt : std::optional<std::size_t>(receiverType),
        receiver.baseReceiver});
    return true;
}

bool ProjectMethodBodyModel::analyzePropertyMember(ExpressionResult& result, const ExpressionResult& receiver,
                                                   const ast::AstNode* expression, const ClassMemberSymbol& caller,
                                                   bool typeReceiver, std::size_t receiverType,
                                                   std::size_t accessingTypeOrdinal, std::size_t methodMemberOrdinal,
                                                   std::size_t scopeOrdinal, diagnostics::DiagnosticEngine& diagnostics,
                                                   bool allowConstructorPropertyWrite)
{
    const std::size_t protectedReceiverType = receiver.baseReceiver ? accessingTypeOrdinal : receiverType;
    const std::vector<std::size_t> propertyGetters =
        stage38AccessorCandidates(receiverType, "get_" + expression->text(), true, true, typeReceiver,
                                  accessingTypeOrdinal, protectedReceiverType);
    const std::vector<std::size_t> propertySetters =
        stage38AccessorCandidates(receiverType, "set_" + expression->text(), true, false, typeReceiver,
                                  accessingTypeOrdinal, protectedReceiverType);
    if (propertyGetters.empty())
    {
        return false;
    }
    const ClassMemberSymbol& getter = memberModel_->members()[propertyGetters.front()];
    if (!typeReceiver && receiver.readonlyBorrowedObject && !getter.declaringTypeIsStruct)
    {
        diagnostics.report(diagnostics::DiagnosticId::InvalidOperand, diagnostics::DiagnosticSeverity::Error,
                           expression->range(), "readonly borrowed object cannot invoke an unchecked property getter");
        return true;
    }
    const std::optional<std::size_t> backing =
        allowConstructorPropertyWrite && propertySetters.empty() && !typeReceiver && !getter.isStatic &&
                caller.kind == ClassMemberKind::Constructor && caller.declaringTypeOrdinal == receiverType &&
                expression->first()->kind() == ast::AstNodeKind::ThisExpression
            ? automaticPropertyBackingField(receiverType, expression->text(), false)
            : std::nullopt;
    if (backing.has_value())
    {
        const ClassMemberSymbol& field = memberModel_->members()[*backing];
        result.typeKey = field.declaredTypeKey;
        result.valid = true;
        result.assignable = true;
        result.addressable = true;
        result.pointerPointeeReadonly = field.declaredPointerPointeeReadonly;
        result.pointerPointeeVolatile = field.declaredPointerPointeeVolatile;
        result.pointerLevelQualifiers = field.declaredPointerLevelQualifiers;
        // C3-04: a C `_Atomic T` field is atomic storage, without ref/in/out. / Un campo C `_Atomic T` es
        //     almacenamiento atomico, sin ref/in/out.
        if (field.cppAtomicStorage)
        {
            result.cppAtomicStorage = true;
            result.addressable = false;
        }
        result.pointerNullable = field.declaredPointerNullable;
        result.pointerHasProvenance = field.declaredPointerHasProvenance;
        result.pointerKnownAlignment = field.declaredPointerKnownAlignment;
        result.pointerAddressSpace = field.declaredPointerAddressSpace;
        result.assignmentMemberOrdinal = *backing;
        result.receiverSyntax = expression->first();
        result.receiverTypeKey = receiver.typeKey;
        result.receiverTypeOrdinal = receiverType;
        recordNameBinding(MethodNameBinding{MethodNameBindingKind::ExplicitThisField,
                                            expression,
                                            methodMemberOrdinal,
                                            scopeOrdinal,
                                            expression->text(),
                                            result.typeKey,
                                            std::nullopt,
                                            std::nullopt,
                                            {*backing},
                                            expression->first(),
                                            receiver.typeKey,
                                            receiverType,
                                            false});
        return true;
    }
    const bool interfaceCall =
        !typeReceiver && interfaceModel_ != nullptr && interfaceModel_->isInterface(receiverType);
    result = resolveSyntheticCall(expression, methodMemberOrdinal, scopeOrdinal, "get_" + expression->text(),
                                  propertyGetters, {}, typeReceiver ? nullptr : expression->first(),
                                  typeReceiver ? "" : receiver.typeKey,
                                  typeReceiver ? std::nullopt : std::optional<std::size_t>(receiverType),
                                  receiver.baseReceiver, interfaceCall, diagnostics, true, receiver.readonlyReceiver);
    result.assignable = !receiver.readonlyReceiver && !propertySetters.empty();
    // NS304-T08-F02: a ref-returning getter is assignable even without a setter.
    // EN: Freeze P3: a `ref readonly` getter is not.
    // ES: Congelamiento P3: un getter `ref readonly` no.
    const bool refGetter = std::any_of(propertyGetters.begin(), propertyGetters.end(),
                                       [&](std::size_t ordinal)
                                       {
                                           return ordinal < memberModel_->members().size() &&
                                                  memberModel_->members()[ordinal].isReferenceReturn &&
                                                  !isReadonlyReferenceReturn(memberModel_->members()[ordinal]);
                                       });
    if (refGetter)
    {
        result.assignable = !receiver.readonlyReceiver;
    }
    result.receiverSyntax = typeReceiver ? nullptr : expression->first();
    result.receiverTypeKey = typeReceiver ? "" : receiver.typeKey;
    result.receiverTypeOrdinal = typeReceiver ? std::nullopt : std::optional<std::size_t>(receiverType);
    result.baseReceiver = receiver.baseReceiver;
    return true;
}

bool ProjectMethodBodyModel::analyzeListPatternLengthMember(ExpressionResult& result, const ExpressionResult& receiver,
                                                            const ast::AstNode* expression,
                                                            const std::vector<std::size_t>& methods, bool typeReceiver,
                                                            std::size_t receiverType, std::size_t methodMemberOrdinal,
                                                            std::size_t scopeOrdinal,
                                                            diagnostics::DiagnosticEngine& diagnostics)
{
    // NS304-T03-F03: the list-pattern lowering marks its length access with
    // "list-pattern-length". Built-ins (array/string/inline) and user fields resolve
    // through the core-op/field paths above; a zero-argument `Length()` METHOD on a
    // borrowed view (Span<T>/ReadOnlySpan<T>/StringView) or a user protocol type is
    // auto-invoked here so the marked `.Length` member resolves to an int value.
    if (typeReceiver || expression->text() != "Length" || expression->auxiliaryText() != "list-pattern-length" ||
        methods.empty())
    {
        return false;
    }
    std::vector<std::size_t> lengthMethods;
    for (const std::size_t ordinal : methods)
    {
        if (ordinal >= memberModel_->members().size())
        {
            continue;
        }
        const ClassMemberSymbol& member = memberModel_->members()[ordinal];
        if (member.parameters.empty() && member.declaredTypeKey == "builtin:int")
        {
            lengthMethods.push_back(ordinal);
        }
    }
    if (lengthMethods.empty())
    {
        return false;
    }
    const std::vector<ExpressionResult> noArguments;
    const bool interfaceCall = interfaceModel_ != nullptr && interfaceModel_->isInterface(receiverType);
    ExpressionResult lengthResult =
        resolveSyntheticCall(expression, methodMemberOrdinal, scopeOrdinal, "Length", std::move(lengthMethods),
                             noArguments, expression->first(), receiver.typeKey, receiverType, receiver.baseReceiver,
                             interfaceCall, diagnostics, true, receiver.readonlyReceiver);
    if (!lengthResult.valid || lengthResult.methodGroup || lengthResult.typeKey != "builtin:int")
    {
        return false;
    }
    result = std::move(lengthResult);
    return true;
}

bool ProjectMethodBodyModel::analyzeMethodGroupMember(ExpressionResult& result, const ExpressionResult& receiver,
                                                      const ast::AstNode* expression,
                                                      const std::vector<std::size_t>& methods, bool typeReceiver,
                                                      std::size_t receiverType, std::size_t methodMemberOrdinal,
                                                      std::size_t scopeOrdinal,
                                                      diagnostics::DiagnosticEngine& diagnostics, bool allowMethodGroup)
{
    if (methods.empty())
    {
        return false;
    }
    result.methodGroup = true;
    result.methodCandidates = methods;
    result.valid = allowMethodGroup;
    result.receiverSyntax = typeReceiver ? nullptr : expression->first();
    result.receiverTypeKey = typeReceiver ? "" : receiver.typeKey;
    result.receiverTypeOrdinal = typeReceiver ? std::nullopt : std::optional<std::size_t>(receiverType);
    result.baseReceiver = receiver.baseReceiver;
    result.readonlyReceiver = receiver.readonlyReceiver;
    result.ownership = receiver.ownership;
    result.readonlyBorrowedObject = receiver.readonlyBorrowedObject;
    result.ownershipFreshOwner = receiver.ownershipFreshOwner;
    result.ownershipSourceLocalOrdinal = receiver.ownershipSourceLocalOrdinal;
    result.ownershipSourceParameterOrdinal = receiver.ownershipSourceParameterOrdinal;
    result.borrowedLocalOrdinal = receiver.borrowedLocalOrdinal;
    // EN: Freeze (plan item 135): the call result may borrow the receiver temporary.
    // ES: Congelamiento (elemento 135 del plan): el resultado de la llamada puede tomar prestado el temporal
    //     receptor.
    result.receiverBorrowsOwnedTemporary = !typeReceiver && carriesOwnedTemporary(receiver);
    const MethodNameBindingKind methodBindingKind = typeReceiver ? MethodNameBindingKind::StaticMethodGroup
                                                    : receiver.baseReceiver
                                                        ? MethodNameBindingKind::ExplicitBaseMethodGroup
                                                    : expression->first()->kind() == ast::AstNodeKind::ThisExpression
                                                        ? MethodNameBindingKind::ExplicitThisMethodGroup
                                                        : MethodNameBindingKind::ExplicitObjectMethodGroup;
    recordNameBinding(MethodNameBinding{
        methodBindingKind, expression, methodMemberOrdinal, scopeOrdinal, expression->text(), "<method-group>",
        std::nullopt, std::nullopt, methods, typeReceiver ? nullptr : expression->first(),
        typeReceiver ? "" : receiver.typeKey, typeReceiver ? std::nullopt : std::optional<std::size_t>(receiverType),
        receiver.baseReceiver});
    if (!allowMethodGroup)
    {
        diagnostics.report(diagnostics::DiagnosticId::InvalidOperand, diagnostics::DiagnosticSeverity::Error,
                           expression->range(),
                           std::string(typeReceiver ? "static" : "instance") + " method group '" + expression->text() +
                               "' can only be used as a call target or converted to a delegate");
    }
    return true;
}

bool ProjectMethodBodyModel::analyzeSynthesizedRootMember(ExpressionResult& result, const ExpressionResult& receiver,
                                                          const ast::AstNode* expression, bool typeReceiver,
                                                          bool receiverIsStruct, bool receiverIsEnumValue,
                                                          bool inaccessibleFound, std::size_t receiverType,
                                                          std::size_t methodMemberOrdinal, std::size_t scopeOrdinal,
                                                          diagnostics::DiagnosticEngine& diagnostics,
                                                          bool allowMethodGroup)
{
    // C8 "type root", struct half. A struct is a VALUE: it has no vtable pointer and no room for
    // one (that is exactly what C6 proved and what the C host header certifies), so it cannot
    // inherit the root's three members the way a class does. It gets them synthesized instead,
    // resolved on the STATIC type -- which is what a struct is -- and lowered inline. No boxing,
    // no allocation, no layout change.
    //
    // This runs only after ordinary member lookup has already failed, so a struct that declares
    // its own ToString/Equals/GetHashCode simply wins; these fill a gap, they never shadow.
    // ID 129, la mitad de los ENUMS. Misma forma exacta que la del struct de abajo y por el mismo
    // motivo: se sintetiza SOLO despues de que la busqueda ordinaria haya fallado, asi que un enum
    // con su propio ToString gana y esto solo rellena el hueco.
    //
    // Solo `ToString`. `Equals` y `GetHashCode` sobre un enum son la comparacion y el hash del
    // entero que hay debajo, y eso ya funciona sin sintetizar nada.
    const bool enumRoot = receiverIsEnumValue && !inaccessibleFound && expression->text() == "ToString";
    const bool structRoot = !typeReceiver && receiverIsStruct && !inaccessibleFound &&
                            (expression->text() == "ToString" || expression->text() == "Equals" ||
                             expression->text() == "GetHashCode" || expression->text() == "Clone") &&
                            aggregateAllowsSynthesizedMember(receiver.typeKey, expression->text());
    if (!enumRoot && !structRoot)
    {
        return false;
    }
    result.methodGroup = true;
    result.methodCandidates.clear();
    result.valid = allowMethodGroup;
    result.receiverSyntax = expression->first();
    result.receiverTypeKey = receiver.typeKey;
    result.receiverTypeOrdinal = receiverType;
    result.typeKey = enumRoot ? kEnumRootFacadeTypeKey : kStructRootFacadeTypeKey;
    recordNameBinding(MethodNameBinding{MethodNameBindingKind::ExplicitObjectMethodGroup,
                                        expression,
                                        methodMemberOrdinal,
                                        scopeOrdinal,
                                        expression->text(),
                                        result.typeKey,
                                        std::nullopt,
                                        std::nullopt,
                                        {},
                                        expression->first(),
                                        receiver.typeKey,
                                        receiverType,
                                        false});
    if (!allowMethodGroup)
    {
        diagnostics.report(
            diagnostics::DiagnosticId::InvalidOperand, diagnostics::DiagnosticSeverity::Error, expression->range(),
            enumRoot ? "enum ToString can only be used as a call target"
                     : "struct root member '" + expression->text() + "' can only be used as a call target");
    }
    return true;
}

void ProjectMethodBodyModel::finishMemberLookup(ExpressionResult& result, const ExpressionResult& receiver,
                                                bool typeReceiver, bool inaccessibleFound,
                                                const ast::AstNode* expression, std::size_t methodMemberOrdinal,
                                                std::size_t scopeOrdinal, diagnostics::DiagnosticEngine& diagnostics,
                                                bool allowMethodGroup)
{
    // NativeSharp T05-F06. Extension lookup is deliberately the last member lookup step:
    // real fields/properties/methods and compiler-provided root members always win. The
    // namespace model has already limited the set to the lexical namespace or explicit using
    // imports, so the receiver's namespace never participates accidentally (no ADL).
    if (!inaccessibleFound && bindExtensionMember(result, receiver, typeReceiver, expression, methodMemberOrdinal,
                                                  scopeOrdinal, diagnostics, allowMethodGroup))
    {
        return;
    }
    // EN: T19-005. A type receiver may name one of its nested types that is not accessible here (a private or
    //     protected C++ record or enum): the diagnostic says so, as for the same type written in a declaration.
    // ES: T19-005. Un receptor de tipo puede nombrar uno de sus tipos anidados que aqui no es accesible (un record
    //     o enum C++ privado o protegido): el diagnostico lo dice, como para el mismo tipo escrito en una
    //     declaracion.
    if (typeReceiver && !inaccessibleFound && nameLookup_ != nullptr && receiver.typeKey.starts_with("type:"))
    {
        const auto owner = nameLookup_->typeOrdinalForIdentity(std::string_view(receiver.typeKey).substr(5));
        for (std::size_t ordinal = 0; owner.has_value() && ordinal < nameLookup_->namedTypes().size(); ++ordinal)
        {
            const NamedTypeDeclaration& nested = nameLookup_->namedTypes()[ordinal];
            if (nested.containingTypeOrdinal != owner || nested.identity.name() != expression->text() ||
                (nested.accessibility != NamedTypeAccessibility::Private &&
                 nested.accessibility != NamedTypeAccessibility::Protected))
            {
                continue;
            }
            diagnostics.report(diagnostics::DiagnosticId::InaccessibleMember, diagnostics::DiagnosticSeverity::Error,
                               expression->range(),
                               "nested type '" + nested.identity.fullyQualifiedName() + "' is " +
                                   namedTypeAccessibilityName(nested.accessibility) +
                                   " and is not accessible here; it is visible "
                                   "only inside '" +
                                   nameLookup_->namedTypes()[*owner].identity.fullyQualifiedName() + "'");
            return;
        }
    }
    if (!inaccessibleFound && memberModel_ != nullptr)
    {
        const std::string_view key = receiver.typeKey;
        const auto owner = key.starts_with("type:") ? key.substr(5) : key;
        const auto* reason = memberModel_->cppNotImportedFieldReason(owner, expression->text());
        if (reason == nullptr)
        {
            reason = memberModel_->cppNotImportedFieldReason(key, expression->text());
        }
        if (reason != nullptr)
        {
            // The usual unknown-member text stays first; the reason follows. / El texto habitual de miembro
            //     desconocido va primero; la razon lo sigue.
            diagnostics.report(diagnostics::DiagnosticId::UnknownMember, diagnostics::DiagnosticSeverity::Error,
                               expression->range(),
                               "receiver/type '" + receiver.typeKey + "' has no compatible member named '" +
                                   expression->text() + "': " + *reason);
            return;
        }
    }
    // X2: the call may name a member function template of a C++ record. / La llamada puede nombrar una plantilla
    //     de funcion miembro de un record C++.
    if (!inaccessibleFound && nameLookup_ != nullptr && receiver.typeKey.starts_with("type:"))
    {
        std::string_view identity = std::string_view(receiver.typeKey).substr(5);
        while (identity.ends_with('*'))
        {
            identity.remove_suffix(1);
        }
        const auto ordinal = nameLookup_->typeOrdinalForIdentity(identity);
        const auto* imported = ordinal ? nameLookup_->cppImportedType(*ordinal) : nullptr;
        if (imported != nullptr && imported->origin == CppImportedTypeOrigin::CppRecord && imported->clangUsr)
        {
            pendingCppMemberTemplate_ =
                PendingCppMemberTemplate{expression, nameLookup_->namedTypes()[*ordinal].projectOrdinal,
                                         "@member:" + *imported->clangUsr + "::" + expression->text()};
        }
    }
    diagnostics.report(
        inaccessibleFound ? diagnostics::DiagnosticId::InaccessibleMember : diagnostics::DiagnosticId::UnknownMember,
        diagnostics::DiagnosticSeverity::Error, expression->range(),
        inaccessibleFound
            ? "member '" + expression->text() + "' is not accessible through receiver/type '" + receiver.typeKey + "'"
            : "receiver/type '" + receiver.typeKey + "' has no compatible member named '" + expression->text() + "'");
}

void ProjectMethodBodyModel::classifyMemberReceiverKinds(bool& receiverIsStruct, bool& receiverIsEnumValue,
                                                         const ExpressionResult& receiver, bool typeReceiver,
                                                         std::size_t receiverType) const
{
    (void)receiver;
    receiverIsStruct = receiverType < nameLookup_->namedTypes().size() &&
                       nameLookup_->namedTypes()[receiverType].kind == NamedTypeDeclarationKind::Struct;
    receiverIsEnumValue = !typeReceiver && receiverType < nameLookup_->namedTypes().size() &&
                          nameLookup_->namedTypes()[receiverType].kind == NamedTypeDeclarationKind::Enum;
}

// EN: Freeze (plan item 131a). A reference or string read from a field of the temporary an owned-returning
//     call made (`Make().Name`), or from a field of such a read (`Make().Inner.Name`), points into an object that
//     the full expression destroys. The flag lets the storing contexts reject it.
// ES: Congelamiento (elemento 131a del plan). Una referencia o string leido de un campo del temporal que creo
//     una llamada con retorno owned (`Make().Name`), o de un campo de esa lectura (`Make().Inner.Name`), apunta a
//     un objeto que la expresion completa destruye. La bandera deja que los contextos que guardan lo rechacen.
//
// EN: Freeze (plan item 135): it also marks a getter result, and the receiver may be a `new` object. A result
//     that is a new owner (an owned-returning getter) does not borrow; a copyable value never does.
// ES: Congelamiento (elemento 135 del plan): tambien marca el resultado de un getter, y el receptor puede ser
//     un objeto `new`. Un resultado que es un owner nuevo (un getter con retorno owned) no toma prestado; un valor
//     copiable nunca.
void ProjectMethodBodyModel::markOwnedTemporaryFieldBorrow(ExpressionResult& result, const ExpressionResult& receiver,
                                                           bool typeReceiver) const
{
    if (typeReceiver || !result.valid || !receiver.valid)
    {
        return;
    }
    if (!isReferenceTypeKey(result.typeKey) && result.typeKey != "builtin:string")
    {
        return;
    }
    if (result.ownership == sema::OwnershipKind::Owned && result.ownershipTransfer)
    {
        return;
    }
    result.borrowsOwnedTemporary = carriesOwnedTemporary(receiver);
}

// EN: Freeze (plan item 135): `receiver` is a temporary whose life the full expression decides (the result of
//     an owned-returning call, or `new` of a class), or a borrow of one.
// ES: Congelamiento (elemento 135 del plan): `receiver` es un temporal cuya vida decide la expresion completa
//     (el resultado de una llamada con retorno owned, o `new` de una clase), o un prestamo de uno.
bool ProjectMethodBodyModel::carriesOwnedTemporary(const ExpressionResult& receiver) const
{
    if (!receiver.valid)
    {
        return false;
    }
    if (receiver.borrowsOwnedTemporary)
    {
        return true;
    }
    const ast::AstNode* syntax = receiver.receiverSyntax;
    if (syntax == nullptr)
    {
        return false;
    }
    if (syntax->kind() == ast::AstNodeKind::ObjectCreationExpression)
    {
        return receiver.ownershipFreshOwner && isReferenceTypeKey(receiver.typeKey) &&
               typeKeyIsOwnable(receiver.typeKey);
    }
    return syntax->kind() == ast::AstNodeKind::CallExpression && receiver.ownership == sema::OwnershipKind::Owned &&
           receiver.ownershipTransfer && !receiver.ownershipSourceLocalOrdinal.has_value() &&
           !receiver.ownershipSourceParameterOrdinal.has_value();
}

ProjectMethodBodyModel::ExpressionResult
ProjectMethodBodyModel::analyzeMember(const ast::AstNode* expression, std::size_t methodMemberOrdinal,
                                      std::size_t scopeOrdinal, diagnostics::DiagnosticEngine& diagnostics,
                                      bool allowMethodGroup, bool allowEvent, bool allowConstructorPropertyWrite)
{
    ExpressionResult result;
    const bool isProjectionReceiver = partialProjectionReceiverDepth_ != 0;
    const bool staticFieldSelection =
        genericModel_ != nullptr && genericModel_->staticFieldAccessSelection(expression) != nullptr;
    if (!staticFieldSelection && analyzeQualifiedNamespaceMember(result, expression, methodMemberOrdinal, scopeOrdinal,
                                                                 diagnostics, allowMethodGroup))
    {
        return result;
    }
    if (expression == nullptr || expression->first() == nullptr || memberModel_ == nullptr || nameLookup_ == nullptr ||
        inheritanceModel_ == nullptr)
    {
        return result;
    }
    const ClassMemberSymbol* caller = methodSymbol(methodMemberOrdinal);
    if (caller == nullptr)
    {
        return result;
    }
    const std::size_t accessingTypeOrdinal = caller->declaringTypeOrdinal;
    ExpressionResult receiver;
    bool typeReceiver = false;
    if (!resolveMemberReceiver(receiver, typeReceiver, expression, accessingTypeOrdinal, methodMemberOrdinal,
                               scopeOrdinal, diagnostics))
    {
        return result;
    }
    if (staticFieldSelection && (typeReceiver || !receiver.receiverTypeOrdinal.has_value()))
    {
        diagnostics.report(diagnostics::DiagnosticId::InvalidMemberAccess, diagnostics::DiagnosticSeverity::Error,
                           expression->range(), "static field selection requires an instance of its declaring type");
        return result;
    }
    if (!staticFieldSelection && analyzeBuiltinMember(result, receiver, typeReceiver, expression, methodMemberOrdinal,
                                                      scopeOrdinal, allowMethodGroup))
    {
        return result;
    }
    if (!staticFieldSelection &&
        analyzeNativeStringFacadeMember(result, receiver, typeReceiver, expression, methodMemberOrdinal, scopeOrdinal,
                                        diagnostics, allowMethodGroup))
    {
        return result;
    }
    if (!validateMemberReceiverType(result, receiver, typeReceiver, expression, methodMemberOrdinal, scopeOrdinal,
                                    diagnostics, allowMethodGroup))
    {
        return result;
    }
    const std::size_t receiverType = *receiver.receiverTypeOrdinal;
    bool receiverIsStruct = false, receiverIsEnumValue = false;
    classifyMemberReceiverKinds(receiverIsStruct, receiverIsEnumValue, receiver, typeReceiver, receiverType);
    std::vector<std::size_t> fields;
    std::vector<std::size_t> events;
    std::vector<std::size_t> methods;
    std::vector<std::size_t> inaccessibleCppMethods;
    bool inaccessibleFound = false;
    if (staticFieldSelection)
    {
        if (!resolveStaticFieldSelection(fields, expression, typeReceiver, receiverType, methodMemberOrdinal,
                                         diagnostics))
        {
            return result;
        }
    }
    else
    {
        collectAccessibleMemberCandidates(fields, events, methods, inaccessibleCppMethods, inaccessibleFound, receiver,
                                          typeReceiver, receiverType, accessingTypeOrdinal, methodMemberOrdinal,
                                          expression->text());
    }
    if (rejectIncompleteMemberReceiver(expression, fields, typeReceiver, scopeOrdinal, diagnostics))
    {
        return result;
    }
    if (analyzeEventMember(result, receiver, expression, events, typeReceiver, receiverType, methodMemberOrdinal,
                           scopeOrdinal, diagnostics, allowEvent))
    {
        return result;
    }
    if (analyzeFieldMember(result, receiver, expression, fields, typeReceiver, isProjectionReceiver, receiverType,
                           methodMemberOrdinal, scopeOrdinal, diagnostics))
    {
        markOwnedTemporaryFieldBorrow(result, receiver, typeReceiver);
        return result;
    }
    if (analyzePropertyMember(result, receiver, expression, *caller, typeReceiver, receiverType, accessingTypeOrdinal,
                              methodMemberOrdinal, scopeOrdinal, diagnostics, allowConstructorPropertyWrite))
    {
        markOwnedTemporaryFieldBorrow(result, receiver, typeReceiver);
        return result;
    }
    if (analyzeListPatternLengthMember(result, receiver, expression, methods, typeReceiver, receiverType,
                                       methodMemberOrdinal, scopeOrdinal, diagnostics))
    {
        return result;
    }
    // After the visible C++ members had no viable overload, a member-template
    // deduction can supply the candidate through its existing extension path.
    // Preserve access checks whenever inaccessible members are present.
    if (!inaccessibleFound && namespaceFunctionModel_ != nullptr &&
        namespaceFunctionModel_->cppMemberTemplateSelection(expression) != nullptr &&
        bindExtensionMember(result, receiver, typeReceiver, expression, methodMemberOrdinal, scopeOrdinal, diagnostics,
                            allowMethodGroup))
    {
        return result;
    }
    if (analyzeMethodGroupMember(result, receiver, expression, methods, typeReceiver, receiverType, methodMemberOrdinal,
                                 scopeOrdinal, diagnostics, allowMethodGroup))
    {
        result.inaccessibleCppMethodCandidates = std::move(inaccessibleCppMethods);
        return result;
    }
    if (analyzeSynthesizedRootMember(result, receiver, expression, typeReceiver, receiverIsStruct, receiverIsEnumValue,
                                     inaccessibleFound, receiverType, methodMemberOrdinal, scopeOrdinal, diagnostics,
                                     allowMethodGroup))
    {
        return result;
    }
    finishMemberLookup(result, receiver, typeReceiver, inaccessibleFound, expression, methodMemberOrdinal, scopeOrdinal,
                       diagnostics, allowMethodGroup);
    return result;
}

std::vector<std::size_t> ProjectMethodBodyModel::stage38AccessorCandidates(
    std::size_t receiverTypeOrdinal, std::string_view accessorName, bool propertyAccessor, bool getter,
    bool typeReceiver, std::size_t accessingTypeOrdinal, std::size_t protectedReceiverTypeOrdinal) const
{
    std::vector<std::size_t> result;
    if (memberModel_ == nullptr || nameLookup_ == nullptr || inheritanceModel_ == nullptr)
    {
        return result;
    }
    const bool interfaceReceiver = interfaceModel_ != nullptr && interfaceModel_->isInterface(receiverTypeOrdinal);
    for (const std::size_t ordinal : memberCandidatesForType(receiverTypeOrdinal, accessorName))
    {
        if (ordinal >= memberModel_->members().size())
        {
            continue;
        }
        const ClassMemberSymbol& member = memberModel_->members()[ordinal];
        if (member.kind != ClassMemberKind::Method)
        {
            continue;
        }
        if (propertyAccessor ? !member.isPropertyAccessor : !member.isIndexerAccessor)
        {
            continue;
        }
        if (getter != member.isGetter)
        {
            continue;
        }
        if (typeReceiver != member.isStatic)
        {
            continue;
        }
        if ((!interfaceReceiver &&
             !ProjectMemberAccessibility::isAccessible(member, accessingTypeOrdinal, protectedReceiverTypeOrdinal,
                                                       *nameLookup_, *inheritanceModel_)) ||
            (interfaceReceiver && member.accessibility != ClassMemberAccessibility::Public))
        {
            continue;
        }
        result.push_back(ordinal);
    }
    return result;
}

std::vector<std::size_t>
ProjectMethodBodyModel::stage38OperatorCandidates(std::string_view operatorTraitKey, std::string_view methodName,
                                                  std::string_view leftTypeKey,
                                                  std::optional<std::string_view> rightTypeKey) const
{
    std::vector<std::size_t> result;
    std::unordered_set<std::size_t> seen;
    if (inheritanceModel_ == nullptr || memberModel_ == nullptr)
    {
        return result;
    }
    const auto appendForType = [&](std::string_view typeKey)
    {
        // C6 "struct members": a user-defined operator is a STATIC method, so nothing about
        // resolving or calling one depends on whether its type is a class or a struct. This used
        // to filter on `isClass`, and that single condition was the entire reason `a + b` on a
        // struct reported "binary operator requires compatible numeric operands" -- the candidate
        // was never even looked for. Measured after removing it: a Vec2 operator+ resolves, and
        // the 8-byte struct travels directly in an i64, which is the correct Win64 ABI for that
        // size. That is what makes vector/matrix math -- the reason structs exist in a game
        // framework -- writable the way it is written everywhere else.
        const std::optional<std::size_t> typeOrdinal = inheritanceModel_->typeOrdinalForTypeKey(typeKey);
        if (!typeOrdinal.has_value())
        {
            return;
        }
        if (interfaceModel_ != nullptr)
        {
            for (const TraitOperatorWitness& witness : interfaceModel_->operatorWitnessesOfType(*typeOrdinal))
            {
                if (witness.langItem != operatorTraitKey ||
                    witness.implementationMemberOrdinal >= memberModel_->members().size() ||
                    seen.contains(witness.implementationMemberOrdinal))
                {
                    continue;
                }
                const ClassMemberSymbol& member = memberModel_->members()[witness.implementationMemberOrdinal];
                if (!member.isUserOperator || !member.isStatic || member.name != methodName ||
                    member.operatorTraitKey != operatorTraitKey)
                {
                    continue;
                }
                seen.insert(witness.implementationMemberOrdinal);
                result.push_back(witness.implementationMemberOrdinal);
            }
        }
        for (const std::size_t ordinal : memberModel_->findMembers(*typeOrdinal, methodName))
        {
            if (ordinal >= memberModel_->members().size() || seen.contains(ordinal))
            {
                continue;
            }
            const ClassMemberSymbol& member = memberModel_->members()[ordinal];
            if (!member.isUserOperator || !member.isStatic || member.operatorTraitKey != operatorTraitKey)
            {
                continue;
            }
            seen.insert(ordinal);
            result.push_back(ordinal);
        }
        // NS304-T08-F04: extension operators (namespace functions) participate in the same lookup.
        if (namespaceFunctionModel_ != nullptr)
        {
            std::vector<std::size_t> fallbackFunctionOrdinals;
            std::span<const std::size_t> functionOrdinals =
                namespaceFunctionModel_->extensionFunctionsNamed(methodName);
            if (!namespaceFunctionModel_->hasExtensionFunctionIndex())
            {
                for (std::size_t ordinal = 0; ordinal < namespaceFunctionModel_->functions().size(); ++ordinal)
                {
                    const NamespaceFunctionSymbol& function = namespaceFunctionModel_->functions()[ordinal];
                    if (function.isExtension && function.name == methodName)
                    {
                        fallbackFunctionOrdinals.push_back(ordinal);
                    }
                }
                functionOrdinals = fallbackFunctionOrdinals;
            }
            for (const std::size_t functionOrdinal : functionOrdinals)
            {
                if (functionOrdinal >= namespaceFunctionModel_->functions().size())
                {
                    continue;
                }
                const std::size_t adapterOrdinal = namespaceCallableBase_ + functionOrdinal;
                if (seen.contains(adapterOrdinal))
                {
                    continue;
                }
                seen.insert(adapterOrdinal);
                result.push_back(adapterOrdinal);
            }
        }
    };
    appendForType(leftTypeKey);
    if (rightTypeKey.has_value())
    {
        appendForType(*rightTypeKey);
    }
    return result;
}
} // namespace nativesharp::frontend
