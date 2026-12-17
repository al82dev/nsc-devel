#include "nativesharp/Frontend/ProjectMethodBodyModel.h"
#include "nativesharp/Frontend/CppImportedEnumNumeric.h"
#include "Support/OwnershipArgumentClassification.h"
#include "Support/OperatorClassification.h"
#include "Support/IntegralConstantArithmetic.h"
#include "Support/OwnershipFlowSnapshotQueries.h"

#include "MethodBodyInternals.h"
#include "CppFlexiblePointerAlignment.h"
#include "CIntegerDivergence.h"
#include "../Internal/Stage37ConstantValue.h"

#include "nativesharp/Frontend/ProjectGenericConstraintModel.h"
#include "nativesharp/Frontend/ProjectGenericModel.h"

#include "nativesharp/Frontend/EnumUnderlyingType.h"

#include "nativesharp/Diagnostics/DiagnosticEngine.h"
#include "nativesharp/Diagnostics/DiagnosticId.h"
#include "nativesharp/Diagnostics/DiagnosticSeverity.h"
#include "nativesharp/Frontend/IntegerLiteralTyping.h"
#include "nativesharp/Interop/CppSessionDiagnostic.h"
#include "nativesharp/Frontend/ProjectIntegerEvaluator.h"
#include "nativesharp/Frontend/ProjectConversionClassifier.h"
#include "nativesharp/Frontend/ProjectMemberAccessibility.h"
#include "nativesharp/Frontend/ProjectCallableResultMerger.h"
#include "nativesharp/Frontend/ProjectCallableWaveReducer.h"
#include "nativesharp/Frontend/ProjectCallableWaveScheduler.h"
#include "nativesharp/Frontend/ProjectReferenceEscapeEvaluator.h"
#include "nativesharp/Language/CallableSemantics.h"
#include "nativesharp/Language/AbiSemantics.h"
#include "nativesharp/Language/CoroutineSemantics.h"
#include "nativesharp/Language/ExpressionErgonomics.h"
#include "nativesharp/Language/GenericSemantics.h"
#include "nativesharp/Language/MemoryModel.h"
#include "nativesharp/Language/SumTypeSemantics.h"
#include "nativesharp/Language/TraitSemantics.h"
#include "nativesharp/Lexer/TokenKind.h"

#include <algorithm>
#include <cctype>
#include <charconv>
#include <chrono>
#include <cmath>
#include <cstdint>
#include <functional>
#include <limits>
#include <ranges>
#include <string>
#include <tuple>
#include <unordered_set>
#include <utility>

namespace nativesharp::frontend
{
using lexer::TokenKind;

namespace
{
// MD1: the value of a C/C++ flag constant written in NativeSharp: a name that selects an imported integral constant
//     (an object-like macro, an enumerator or a C++ constant), or `|`, `&` and `^` of such names and integer
//     literals with at least one name. Null for anything else and for a negative value.
struct ImportedFlagValue
{
    std::uint64_t bits = 0;
    bool imported = false;
};

std::optional<ImportedFlagValue> importedFlagConstant(const ProjectNamespaceFunctionModel* functions,
                                                      const ast::AstNode* syntax)
{
    if (functions == nullptr || syntax == nullptr)
    {
        return std::nullopt;
    }
    if (syntax->kind() == ast::AstNodeKind::IntegerLiteralExpression)
    {
        return ImportedFlagValue{syntax->integerValue(), false};
    }
    if (syntax->kind() == ast::AstNodeKind::IdentifierExpression ||
        syntax->kind() == ast::AstNodeKind::MemberExpression)
    {
        const NamespaceStateReferenceBinding* reference = functions->stateReferenceBinding(syntax);
        if (reference == nullptr || reference->candidateStateOrdinals.empty())
        {
            return std::nullopt;
        }
        std::optional<std::uint64_t> value;
        for (const std::size_t ordinal : reference->candidateStateOrdinals)
        {
            if (ordinal >= functions->states().size())
            {
                return std::nullopt;
            }
            const NamespaceStateSymbol& state = functions->states()[ordinal];
            if (!state.isConst || !state.isCppEnumConstant || !state.cppImportError.empty() ||
                state.initializerKind != NamespaceStateInitializerKind::Integer ||
                !ProjectTypeConversion::isIntegral(state.declaredTypeKey))
            {
                return std::nullopt;
            }
            const std::uint64_t bits = ProjectIntegerEvaluator::normalize(state.integerValue, state.declaredTypeKey);
            if (isSignedIntegralType(state.declaredTypeKey) && signedIntegral(bits, state.declaredTypeKey) < 0)
            {
                return std::nullopt;
            }
            if (value && *value != bits)
            {
                return std::nullopt;
            }
            value = bits;
        }
        return ImportedFlagValue{*value, true};
    }
    if (syntax->kind() != ast::AstNodeKind::BinaryExpression)
    {
        return std::nullopt;
    }
    const TokenKind operation = syntax->tokenKind();
    if (operation != TokenKind::Pipe && operation != TokenKind::Amp && operation != TokenKind::Caret)
    {
        return std::nullopt;
    }
    const auto left = importedFlagConstant(functions, syntax->first());
    const auto right = importedFlagConstant(functions, syntax->second());
    if (!left || !right)
    {
        return std::nullopt;
    }
    const std::uint64_t bits = operation == TokenKind::Pipe  ? (left->bits | right->bits)
                               : operation == TokenKind::Amp ? (left->bits & right->bits)
                                                             : (left->bits ^ right->bits);
    return ImportedFlagValue{bits, left->imported || right->imported};
}
} // namespace

using method_body_detail::pointerContract;
using method_body_detail::Stage37ConstantKind;
using method_body_detail::Stage37ConstantValue;
using method_body_detail::writeMethodBodyTrace;

ProjectMethodBodyModel::ExpressionResult
ProjectMethodBodyModel::analyzeUnary(const ast::AstNode* expression, std::size_t methodMemberOrdinal,
                                     std::size_t scopeOrdinal, diagnostics::DiagnosticEngine& diagnostics,
                                     bool allowMethodGroup)
{
    const std::optional<ExpressionResult> operand =
        analyzeUnaryOperand(expression, methodMemberOrdinal, scopeOrdinal, diagnostics, allowMethodGroup);
    if (!operand.has_value())
    {
        return {};
    }
    // The enclosing call supplies the function-pointer type for an addressed
    // method group. Binding that group performs signature and ABI checks.
    if (allowMethodGroup && expression->tokenKind() == TokenKind::Amp && operand->methodGroup)
    {
        return *operand;
    }
    if (ExpressionResult cppPrefix;
        tryCppPrefixIncrement(expression, *operand, methodMemberOrdinal, scopeOrdinal, cppPrefix))
    {
        return cppPrefix;
    }
    const std::optional<ExpressionResult> overloaded =
        analyzeOverloadedUnary(expression, *operand, methodMemberOrdinal, scopeOrdinal, diagnostics);
    if (overloaded.has_value())
    {
        return *overloaded;
    }
    const TokenKind operation = expression->tokenKind();
    if (operation == TokenKind::Bang)
    {
        return analyzeLogicalNot(expression, *operand, diagnostics);
    }
    if (operation == TokenKind::Amp)
    {
        return analyzeAddressOf(expression, *operand, diagnostics);
    }
    if (operation == TokenKind::Star)
    {
        return analyzeDereference(expression, *operand, diagnostics);
    }
    if (operation == TokenKind::PlusPlus || operation == TokenKind::MinusMinus)
    {
        return analyzeIncrementOrDecrement(expression, *operand, diagnostics);
    }
    // EN: T08-D11. NativeSharp's rule stays: the result keeps the narrow type. A C operand gets the explicit
    //     correction, because C promotes it to `int`.
    // ES: T08-D11. Se conserva la regla de NativeSharp: el resultado mantiene el tipo estrecho. Un operando C
    //     recibe la correccion explicita, porque C lo promueve a `int`.
    if ((operation == TokenKind::Minus || operation == TokenKind::Tilde) && operand->cppCOrigin &&
        method_body_detail::cPromotedNarrowInteger(operand->typeKey))
    {
        diagnostics.report(
            diagnostics::DiagnosticId::CppInteropDiagnostic, diagnostics::DiagnosticSeverity::Warning,
            expression->range(),
            method_body_detail::cUnaryDivergenceMessage(operation == TokenKind::Minus ? '-' : '~', operand->typeKey));
    }
    return analyzeUnaryNumeric(expression, *operand, diagnostics);
}

// ¿ESTE DIVISOR ES UN CERO QUE EL COMPILADOR YA CONOCE?
//
// Dos formas, y la segunda es la que faltaba:
//
//   * una CONSTANTE de la propia expresion -- `x / 0`, `x / (2 - 2)`, un miembro `const` de tipo.
//     Esas llegan plegadas en `ExpressionResult::integerConstant`.
//   * un LOCAL `const` cuyo valor es cero -- `const int cero = 0; ... x / cero;`. Ese no llegaba:
//     `integerConstant` no se rellena para un identificador, y a proposito, porque ese campo lo
//     consume `commonNumericType` para decidir promociones y darle valor a cada `const` local
//     cambiaria el tipo de expresiones que hoy compilan.
//
// Por eso el valor del local se guarda aparte, al declararlo (MethodLocalSymbol::
// constantIntegerValue), y se lee aqui y en ningun otro sitio.
//
// LO QUE SIGUE FUERA, dicho para que nadie lo herede como cubierto y MEDIDO, no supuesto:
//
//   * `const int a = 5; const int b = 5; const int cero = a - b;` -- un `const` local derivado de
//     OTROS `const` locales NO se pliega, asi que `x / cero` compila. El motivo es concreto: el
//     evaluador resuelve nombres a traves de un ConstantMemberResolver que sabe de MIEMBROS
//     `const` de tipo, no de locales, y los locales dependen del ambito, que el evaluador no
//     tiene. Cerrarlo es darle al resolvedor un espacio de ordinales para locales; se puede, y no
//     se ha hecho.
//   * cualquier divisor que no sea constante.
//
// Para los dos, la guarda en tiempo de ejecucion es la respuesta y es correcta: el programa muere
// con DivisionByZero en vez de compilar a poison. Esto solo adelanta el aviso donde se puede.
bool ProjectMethodBodyModel::divisorIsConstantZero(const ast::AstNode* divisorSyntax, const ExpressionResult& divisor,
                                                   std::size_t scopeOrdinal) const
{
    if (divisor.integerConstant.has_value() && divisor.integerConstant->value == 0)
    {
        return true;
    }
    if (divisorSyntax == nullptr || divisorSyntax->kind() != ast::AstNodeKind::IdentifierExpression)
    {
        return false;
    }
    const std::optional<ScopeName> name = lookupScopeName(scopeOrdinal, divisorSyntax->text());
    if (!name.has_value() || name->kind != ScopeNameKind::Local || name->semanticOrdinal >= locals_.size())
    {
        return false;
    }
    const MethodLocalSymbol& local = locals_[name->semanticOrdinal];
    return local.isConst && local.constantIntegerValue.has_value() && *local.constantIntegerValue == 0;
}

void ProjectMethodBodyModel::analyzeLogicalBinaryStep(ExpressionResult& accumulated, const ast::AstNode* logical,
                                                      TokenKind operation, std::size_t methodMemberOrdinal,
                                                      std::size_t scopeOrdinal,
                                                      diagnostics::DiagnosticEngine& diagnostics)
{
    const OwnershipFlowSnapshot afterLeft = captureOwnershipFlow();
    OwnershipFlowSnapshot leftTrue = afterLeft;
    OwnershipFlowSnapshot leftFalse = afterLeft;
    if (const auto flow = conditionFlowBySyntax_.find(logical->first()); flow != conditionFlowBySyntax_.end())
    {
        leftTrue = flow->second.whenTrue;
        leftFalse = flow->second.whenFalse;
    }
    ExpressionResult right;
    const OwnershipFlowSnapshot& rhsEntry = operation == TokenKind::AmpAmp ? leftTrue : leftFalse;
    const OwnershipFlowSnapshot rhsEvaluated =
        analyzeBranchState(rhsEntry,
                           [&]
                           {
                               right =
                                   analyzeExpression(logical->second(), methodMemberOrdinal, scopeOrdinal, diagnostics);
                           });
    OwnershipFlowSnapshot rightTrue = rhsEvaluated;
    OwnershipFlowSnapshot rightFalse = rhsEvaluated;
    if (const auto flow = conditionFlowBySyntax_.find(logical->second()); flow != conditionFlowBySyntax_.end())
    {
        rightTrue = flow->second.whenTrue;
        rightFalse = flow->second.whenFalse;
    }
    ConditionFlowStates conditionFlow;
    if (operation == TokenKind::AmpAmp)
    {
        conditionFlow.whenTrue = rightTrue;
        conditionFlow.whenFalse = joinOwnershipFlow(leftFalse, rightFalse);
    }
    else
    {
        conditionFlow.whenTrue = joinOwnershipFlow(leftTrue, rightTrue);
        conditionFlow.whenFalse = rightFalse;
    }
    conditionFlowBySyntax_.insert_or_assign(logical, conditionFlow);
    commitBranchJoin(conditionFlow.whenTrue, conditionFlow.whenFalse);
    if (!accumulated.valid || !right.valid)
    {
        accumulated = {};
        return;
    }
    if ((accumulated.typeKey != "builtin:bool" && !classifyImportedConditionConversion(accumulated).exists()) ||
        (right.typeKey != "builtin:bool" && !classifyImportedConditionConversion(right).exists()))
    {
        diagnostics.report(diagnostics::DiagnosticId::InvalidOperand, diagnostics::DiagnosticSeverity::Error,
                           logical->range(), "logical operators require bool operands");
        accumulated = {};
        return;
    }
    accumulated = {};
    accumulated.typeKey = "builtin:bool";
    accumulated.valid = true;
}

ProjectMethodBodyModel::ExpressionResult
ProjectMethodBodyModel::analyzeLogicalBinary(const ast::AstNode* expression, std::size_t methodMemberOrdinal,
                                             std::size_t scopeOrdinal, diagnostics::DiagnosticEngine& diagnostics)
{
    const TokenKind operation = expression->tokenKind();
    // Long left-associative logical chains must not consume one native stack frame per operand.
    // Besides exhausting the Windows stack in O0 host builds, recursive descent is unnecessary:
    // every node in a homogeneous &&/|| left spine has the same ordered short-circuit contract.
    std::vector<const ast::AstNode*> logicalChain;
    const ast::AstNode* leftmost = expression;
    while (leftmost != nullptr && leftmost->kind() == ast::AstNodeKind::BinaryExpression &&
           leftmost->tokenKind() == operation)
    {
        logicalChain.push_back(leftmost);
        leftmost = leftmost->first();
    }
    std::ranges::reverse(logicalChain);
    ExpressionResult accumulated = analyzeExpression(leftmost, methodMemberOrdinal, scopeOrdinal, diagnostics);
    for (const ast::AstNode* logical : logicalChain)
    {
        analyzeLogicalBinaryStep(accumulated, logical, operation, methodMemberOrdinal, scopeOrdinal, diagnostics);
    }
    return accumulated;
}

bool ProjectMethodBodyModel::analyzeStringBinary(ExpressionResult& result, const ast::AstNode* expression,
                                                 const ExpressionResult& left, const ExpressionResult& right,
                                                 TokenKind operation, std::size_t methodMemberOrdinal,
                                                 std::size_t scopeOrdinal)
{
    const bool leftStringLike = left.typeKey == "builtin:string" || left.typeKey == "string-literal";
    const bool rightStringLike = right.typeKey == "builtin:string" || right.typeKey == "string-literal";
    // A string compared with the null literal is reference identity, not content equality.
    // Compute this before the string intrinsic branch so both operand orders and both equality
    // operators share the same null-safe path as every other reference type.
    const bool nullLiteralOperand =
        (expression->first() != nullptr && expression->first()->kind() == ast::AstNodeKind::NullLiteralExpression) ||
        (expression->second() != nullptr && expression->second()->kind() == ast::AstNodeKind::NullLiteralExpression);
    if (nullLiteralOperand || !leftStringLike || !rightStringLike)
    {
        return false;
    }
    if (operation == TokenKind::Plus)
    {
        result.typeKey = "builtin:string";
        result.valid = true;
        result.ownership = sema::OwnershipKind::Owned;
        result.ownershipTransfer = true;
        result.ownershipFreshOwner = true;
        coreBindings_.push_back(MethodCoreBinding{MethodCoreOperationKind::StringConcat, expression,
                                                  methodMemberOrdinal, scopeOrdinal, result.typeKey, "builtin:string",
                                                  false, std::nullopt, std::nullopt});
        return true;
    }
    // EN: L-046. `<`, `<=`, `>`, `>=` between strings compare their contents in ordinal (byte) order, as
    //     String.CompareOrdinal does; before they compared the addresses, so `SortedList<string, T>` (which orders
    //     its keys with `<`) lost a key built at run time. The same core operation as `==` carries the operator.
    // ES: L-046. `<`, `<=`, `>`, `>=` entre strings comparan su contenido en orden ordinal (bytes), como
    //     String.CompareOrdinal; antes comparaban direcciones y `SortedList<string, T>` perdia claves.
    const bool relational = operation == TokenKind::Less || operation == TokenKind::LessEqual ||
                            operation == TokenKind::Greater || operation == TokenKind::GreaterEqual;
    if (operation != TokenKind::EqualEqual && operation != TokenKind::BangEqual && !relational)
    {
        return false;
    }
    result.typeKey = "builtin:bool";
    result.valid = true;
    coreBindings_.push_back(MethodCoreBinding{MethodCoreOperationKind::StringEquals, expression, methodMemberOrdinal,
                                              scopeOrdinal, result.typeKey, "builtin:string", false, std::nullopt,
                                              std::nullopt});
    return true;
}

bool ProjectMethodBodyModel::analyzeOverloadedBinary(ExpressionResult& result, const ast::AstNode* expression,
                                                     const ExpressionResult& left, const ExpressionResult& right,
                                                     TokenKind operation, std::size_t methodMemberOrdinal,
                                                     std::size_t scopeOrdinal,
                                                     diagnostics::DiagnosticEngine& diagnostics)
{
    const std::string operatorName = stage38OperatorMethodName(operation, 2);
    const std::string operatorTraitKey = stage38OperatorTraitKey(operation, 2);
    // A comparison against the `null` LITERAL does not bind to a user-defined operator. Without
    // this, the guard every `operator ==` has to open with was itself the recursion:
    //
    //     public static bool operator ==(Node left, Node right)
    //     {
    //         if (left == null) { return right == null; }   // <- calls op_Equality(left, null)
    //
    // The static type of `left` is `Node`, so `left == null` resolved to the user operator like
    // any other comparison, and the emitted IR called op_Equality with a null second argument --
    // five recursive calls in a six-line operator. It compiled clean and died of stack overflow.
    //
    // This is a DELIBERATE DEVIATION from C#, and worth saying so plainly: in real C# that line
    // does recurse, and the escapes are `(object)left == null` or `left is null`. NativeSharp has
    // no `is null`, and until C8 had no `object` to cast to either, so the trap had no exit at
    // all. It is a bad default for a language without a GC and without those escapes -- the cost
    // of the deviation is that a user operator can no longer observe a comparison against the
    // null literal, which is a thing nobody wants; the benefit is that the obvious, correct-
    // looking guard stops being a hang. A comparison against null is reference identity, and
    // that is what it now lowers to.
    const bool nullLiteralOperand =
        (expression->first() != nullptr && expression->first()->kind() == ast::AstNodeKind::NullLiteralExpression) ||
        (expression->second() != nullptr && expression->second()->kind() == ast::AstNodeKind::NullLiteralExpression);
    if (operatorName.empty() || operatorTraitKey.empty() || nullLiteralOperand)
    {
        return false;
    }
    std::vector<std::size_t> candidates =
        stage38OperatorCandidates(operatorTraitKey, operatorName, left.typeKey, right.typeKey);
    // EN: X2. A C++ record operand may take an operator function template of its namespace (std's
    //     `operator==(const basic_string&, const char*)`): when no overload resolves, the operand types are recorded
    //     for Clang to deduce one, as for a call (T13-005), and the bodies are analyzed again.
    // ES: X2. Un operando record C++ puede tomar una plantilla de funcion operador de su namespace: si ninguna
    //     sobrecarga resuelve, se registran los tipos de los operandos para que Clang deduzca una.
    const auto recordOperatorTemplateDeduction = [&]
    {
        if (namespaceFunctionModel_ == nullptr || nameLookup_ == nullptr)
        {
            return;
        }
        std::string spelling;
        switch (operation)
        {
        case TokenKind::EqualEqual:
            spelling = "==";
            break;
        case TokenKind::BangEqual:
            spelling = "!=";
            break;
        case TokenKind::Less:
            spelling = "<";
            break;
        case TokenKind::LessEqual:
            spelling = "<=";
            break;
        case TokenKind::Greater:
            spelling = ">";
            break;
        case TokenKind::GreaterEqual:
            spelling = ">=";
            break;
        case TokenKind::Plus:
            spelling = "+";
            break;
        case TokenKind::Minus:
            spelling = "-";
            break;
        case TokenKind::Star:
            spelling = "*";
            break;
        case TokenKind::Slash:
            spelling = "/";
            break;
        case TokenKind::Percent:
            spelling = "%";
            break;
        case TokenKind::LessLess:
            spelling = "<<";
            break;
        case TokenKind::GreaterGreater:
            spelling = ">>";
            break;
        case TokenKind::Amp:
            spelling = "&";
            break;
        case TokenKind::Pipe:
            spelling = "|";
            break;
        case TokenKind::Caret:
            spelling = "^";
            break;
        default:
            return;
        }
        CppTemplateDeductionRequest request;
        request.syntax = expression;
        request.range = expression->range();
        for (const ExpressionResult* operand : {&left, &right})
        {
            std::string_view identity = operand->typeKey;
            if (identity.starts_with("type:"))
            {
                identity.remove_prefix(5);
                const auto ordinal = nameLookup_->typeOrdinalForIdentity(identity);
                const auto* imported = ordinal ? nameLookup_->cppImportedType(*ordinal) : nullptr;
                if (imported != nullptr && imported->origin == CppImportedTypeOrigin::CppRecord && imported->clangUsr)
                {
                    if (request.qualifiedNames.empty())
                    {
                        request.projectOrdinal = nameLookup_->namedTypes()[*ordinal].projectOrdinal;
                    }
                    request.qualifiedNames.push_back("@operator:" + *imported->clangUsr + "::operator" + spelling);
                }
            }
            request.argumentTypeKeys.push_back(operand->typeKey == "string-literal"
                                                   ? operand->typeKey
                                                   : (operand->addressable ? "lvalue:" : "") + operand->typeKey);
        }
        if (!request.qualifiedNames.empty())
        {
            recordCppTemplateDeductionInCallable(std::move(request));
        }
        // Binary operators may also be templates declared on the left operand's C++ record.
        if (left.typeKey.starts_with("type:") && !left.typeKey.ends_with('*'))
        {
            const auto ordinal = nameLookup_->typeOrdinalForIdentity(std::string_view(left.typeKey).substr(5));
            const auto* imported = ordinal ? nameLookup_->cppImportedType(*ordinal) : nullptr;
            if (imported != nullptr && imported->origin == CppImportedTypeOrigin::CppRecord && imported->clangUsr)
            {
                CppTemplateDeductionRequest member;
                member.syntax = expression;
                member.range = expression->range();
                member.projectOrdinal = nameLookup_->namedTypes()[*ordinal].projectOrdinal;
                member.qualifiedNames = {"@member:" + *imported->clangUsr + "::operator" + spelling};
                member.argumentTypeKeys = {right.typeKey == "string-literal"
                                               ? right.typeKey
                                               : (right.addressable ? "lvalue:" : "") + right.typeKey};
                recordCppTemplateDeductionInCallable(std::move(member));
            }
        }
    };
    if (candidates.empty())
    {
        recordOperatorTemplateDeduction();
        return false;
    }
    const std::vector<ExpressionResult> arguments = {left, right};
    // EN: OE1. An operator function imported from C or C++ is a candidate by its name alone, so every operator
    //     of the referenced headers (`operator==(const Vec3&, const Vec3&)`) is found for any operands.
    //     When neither operand is an imported type and every candidate is such an operator, no candidate can be
    //     what the expression means unless one accepts the operands: if none does, the expression keeps its
    //     built-in meaning (reference identity of two objects, struct equality), as without those headers.
    // ES: OE1. Una funcion operador importada de C o C++ es candidata solo por su nombre, asi que cada operador de
    //     los encabezados referidos se encuentra para cualquier operando. Si ningun operando es un tipo importado y
    //     todos los candidatos son de esos operadores, ninguno es lo que la expresion significa salvo que acepte
    //     los operandos: si ninguno lo hace, la expresion conserva su significado incorporado.
    const auto importedOperand = [&](const ExpressionResult& operand)
    {
        if (nameLookup_ == nullptr || !operand.typeKey.starts_with("type:"))
        {
            return false;
        }
        const auto ordinal = nameLookup_->typeOrdinalForIdentity(std::string_view(operand.typeKey).substr(5));
        return ordinal.has_value() && nameLookup_->cppImportedType(*ordinal) != nullptr;
    };
    const auto importedOperatorFunction = [&](std::size_t ordinal)
    {
        return namespaceFunctionModel_ != nullptr && ordinal >= namespaceCallableBase_ &&
               ordinal - namespaceCallableBase_ < namespaceFunctionModel_->functions().size() &&
               namespaceFunctionModel_->functions()[ordinal - namespaceCallableBase_].cppReturnType.has_value();
    };
    if (!importedOperand(left) && !importedOperand(right) && std::ranges::all_of(candidates, importedOperatorFunction))
    {
        diagnostics::DiagnosticEngine probe;
        std::vector<std::size_t> probeCandidates = candidates;
        if (!resolveSyntheticCall(expression, methodMemberOrdinal, scopeOrdinal, operatorName,
                                  std::move(probeCandidates), arguments, nullptr, {}, std::nullopt, false, false, probe,
                                  true)
                 .valid)
        {
            return false;
        }
    }
    // EN: Item 9.9. When both operands also admit the built-in integer operation (integers, C enums, unscoped
    //     C++ enums), a user operator that does not fit is not an error: as in C++, the built-in one applies.
    // ES: Item 9.9. Si ambos operandos admiten tambien la operacion entera incorporada (enteros, enums C, enums
    //     C++ sin ambito), un operador de usuario que no encaja no es error: como en C++, se usa el incorporado.
    const auto builtinOperand = [&](const ExpressionResult& operand)
    {
        return cppImportedCEnumUnderlying(nameLookup_, operand.typeKey).has_value() ||
               (ProjectTypeConversion::isIntegral(operand.typeKey) && operand.typeKey != "builtin:bool");
    };
    // EN: Two operands of the same NativeSharp enum have the built-in operation too: an imported C++ operator
    //     (GLM's `operator==` templates over vec/mat) that does not take them does not hide it
    //     (`direction == CameraMovement.Forward` in a project that includes glm/glm.hpp).
    // ES: Dos operandos del mismo enum NativeSharp tambien tienen la operacion incorporada: un operador C++
    //     importado que no los acepta no la oculta.
    const bool sameNativeEnum = left.typeKey == right.typeKey && isEnumTypeKey(left.typeKey) &&
                                !cppImportedCEnumUnderlying(nameLookup_, left.typeKey).has_value();
    if (sameNativeEnum || ((cppImportedCEnumUnderlying(nameLookup_, left.typeKey) ||
                            cppImportedCEnumUnderlying(nameLookup_, right.typeKey)) &&
                           builtinOperand(left) && builtinOperand(right)))
    {
        diagnostics::DiagnosticEngine probe;
        ExpressionResult tried =
            resolveSyntheticCall(expression, methodMemberOrdinal, scopeOrdinal, operatorName, candidates, arguments,
                                 nullptr, {}, std::nullopt, false, false, probe, true);
        if (!tried.valid)
        {
            return false;
        }
    }
    {
        diagnostics::DiagnosticEngine probe;
        std::vector<std::size_t> probeCandidates = candidates;
        bool needCharStreamTemplate = false;
        if (operation == TokenKind::LessLess && namespaceFunctionModel_ != nullptr &&
            (right.typeKey == "string-literal" || right.typeKey == "builtin:sbyte*"))
        {
            bool hasCharPtrCandidate = false;
            for (const std::size_t ordinal : candidates)
            {
                if (ordinal >= namespaceCallableBase_ &&
                    ordinal - namespaceCallableBase_ < namespaceFunctionModel_->functions().size())
                {
                    const auto& fn = namespaceFunctionModel_->functions()[ordinal - namespaceCallableBase_];
                    if (fn.cppParameterTypes.size() == 2 &&
                        (fn.cppParameterTypes[1].canonicalSpelling == "const char *" ||
                         fn.cppParameterTypes[1].canonicalSpelling == "char const *"))
                    {
                        hasCharPtrCandidate = true;
                        break;
                    }
                }
            }
            needCharStreamTemplate = !hasCharPtrCandidate;
        }
        if (needCharStreamTemplate || !resolveSyntheticCall(expression, methodMemberOrdinal, scopeOrdinal, operatorName,
                                                            std::move(probeCandidates), arguments, nullptr, {},
                                                            std::nullopt, false, false, probe, true)
                                           .valid)
        {
            recordOperatorTemplateDeduction();
        }
    }
    ExpressionResult overloaded =
        resolveSyntheticCall(expression, methodMemberOrdinal, scopeOrdinal, operatorName, std::move(candidates),
                             arguments, nullptr, {}, std::nullopt, false, false, diagnostics, true);
    // OP1: when no overload is viable, the C/C++ operators of the expression that could not be imported say why.
    if (!overloaded.valid)
    {
        const ClassMemberSymbol* callerSym = methodSymbol(methodMemberOrdinal);
        const std::optional<std::size_t> callerProject =
            (callerSym != nullptr && nameLookup_ != nullptr &&
             callerSym->declaringTypeOrdinal < nameLookup_->namedTypes().size())
                ? std::optional<std::size_t>(nameLookup_->namedTypes()[callerSym->declaringTypeOrdinal].projectOrdinal)
                : std::nullopt;
        for (auto& note : cppOperatorImportNotes(expression, left, right, false, callerProject))
        {
            diagnostics.report(diagnostics::DiagnosticId::InvalidOperand, diagnostics::DiagnosticSeverity::Note,
                               expression->range(), std::move(note));
        }
    }
    if (overloaded.valid)
    {
        // EN: T19-007. An operator that returns a reference (a C++ `P& operator<<(P&, int)`) denotes the place it
        //     returns, as finishSyntheticCall says; any other operator result is a value.
        // ES: T19-007. Un operador que devuelve una referencia (un `P& operator<<(P&, int)` de C++) denota el lugar
        //     que devuelve, como dice finishSyntheticCall; cualquier otro resultado de operador es un valor.
        if (!overloaded.addressable)
        {
            overloaded.assignable = false;
            overloaded.addressable = false;
        }
        result = std::move(overloaded);
    }
    return true;
}

bool ProjectMethodBodyModel::analyzePortableSimdBinary(ExpressionResult& result, const ast::AstNode* expression,
                                                       const ExpressionResult& left, const ExpressionResult& right,
                                                       TokenKind operation,
                                                       diagnostics::DiagnosticEngine& diagnostics) const
{
    // NativeSharp portable vectors are structural value types. Operations never mix lane
    // shapes implicitly: that keeps AVX2 lowering and scalar fallback observably identical.
    const auto leftSimd = language::parsePortableSimdType(left.typeKey);
    const auto rightSimd = language::parsePortableSimdType(right.typeKey);
    if (!leftSimd.has_value() && !rightSimd.has_value())
    {
        return false;
    }
    if (!leftSimd.has_value() || !rightSimd.has_value() || left.typeKey != right.typeKey)
    {
        diagnostics.report(diagnostics::DiagnosticId::InvalidOperand, diagnostics::DiagnosticSeverity::Error,
                           expression->range(),
                           "portable SIMD operands must have exactly the same lane type and lane count");
        return true;
    }
    const bool bitwiseOperation =
        operation == TokenKind::Amp || operation == TokenKind::Pipe || operation == TokenKind::Caret;
    const bool arithmeticOperation = operation == TokenKind::Plus || operation == TokenKind::Minus ||
                                     operation == TokenKind::Star || operation == TokenKind::Slash ||
                                     operation == TokenKind::Percent;
    if (isComparison(operation))
    {
        language::PortableSimdType mask = *leftSimd;
        mask.mask = true;
        mask.laneKind = language::SimdLaneKind::Mask;
        result.typeKey = language::portableSimdTypeIdentity(mask);
        result.valid = true;
        return true;
    }
    if ((leftSimd->mask && bitwiseOperation) ||
        (!leftSimd->mask &&
         (arithmeticOperation || (bitwiseOperation && leftSimd->laneKind != language::SimdLaneKind::FloatingPoint))))
    {
        result.typeKey = left.typeKey;
        result.valid = true;
        return true;
    }
    diagnostics.report(diagnostics::DiagnosticId::InvalidOperand, diagnostics::DiagnosticSeverity::Error,
                       expression->range(), "operator is not defined for this portable SIMD lane kind");
    return true;
}

bool ProjectMethodBodyModel::analyzeEnumBinary(ExpressionResult& result, const ast::AstNode* expression,
                                               const ExpressionResult& left, const ExpressionResult& right,
                                               TokenKind operation, diagnostics::DiagnosticEngine& diagnostics) const
{
    // NSC-LIMIT-012. Bitwise operations between values of the exact same enum preserve that enum.
    // Mixing enum/integer or two distinct enums remains invalid; this does not introduce general
    // implicit numeric conversions for enums.
    const bool bitwise = operation == TokenKind::Amp || operation == TokenKind::Pipe || operation == TokenKind::Caret;
    const auto leftCEnum = cppImportedCEnumUnderlying(nameLookup_, left.typeKey);
    const auto rightCEnum = cppImportedCEnumUnderlying(nameLookup_, right.typeKey);
    if (bitwise && (leftCEnum || rightCEnum) && (!isEnumTypeKey(left.typeKey) || leftCEnum) &&
        (!isEnumTypeKey(right.typeKey) || rightCEnum))
    {
        return false;
    }
    if (bitwise && (isEnumTypeKey(left.typeKey) || isEnumTypeKey(right.typeKey)))
    {
        if (left.typeKey != right.typeKey || !isEnumTypeKey(left.typeKey))
        {
            diagnostics.report(diagnostics::DiagnosticId::InvalidOperand, diagnostics::DiagnosticSeverity::Error,
                               expression->range(), "bitwise enum operands must have exactly the same enum type");
            return true;
        }
        result.typeKey = left.typeKey;
        result.valid = true;
        return true;
    }
    // C#'s narrow implicit enumeration conversion: the integer literal zero may stand for the
    // zero value of any enum. Keep this local to equality/inequality; it does not make arbitrary
    // integers comparable with enums, and it does not erase the nominal distinction between two
    // different enum types.
    const bool leftZero = expression->first() != nullptr &&
                          expression->first()->kind() == ast::AstNodeKind::IntegerLiteralExpression &&
                          expression->first()->integerValue() == 0;
    const bool rightZero = expression->second() != nullptr &&
                           expression->second()->kind() == ast::AstNodeKind::IntegerLiteralExpression &&
                           expression->second()->integerValue() == 0;
    const bool enumZeroComparison =
        (operation == TokenKind::EqualEqual || operation == TokenKind::BangEqual) &&
        ((isEnumTypeKey(left.typeKey) && rightZero) || (isEnumTypeKey(right.typeKey) && leftZero));
    if (!enumZeroComparison)
    {
        return false;
    }
    result.typeKey = "builtin:bool";
    result.valid = true;
    return true;
}

bool ProjectMethodBodyModel::analyzeStructComparison(ExpressionResult& result, const ast::AstNode* expression,
                                                     const ExpressionResult& left, const ExpressionResult& right,
                                                     TokenKind operation, std::size_t methodMemberOrdinal,
                                                     std::size_t scopeOrdinal,
                                                     diagnostics::DiagnosticEngine& diagnostics)
{
    // NSC-LIMIT-004. `left == right` SOBRE DOS STRUCTS.
    //
    // Va antes del bloque generico de comparacion y despues de los operadores definidos por el
    // usuario, que es el orden correcto: un struct que declara su propio `operator ==` gana, y
    // esto es lo que hace el resto.
    //
    // LO QUE PASABA ANTES. El bloque de abajo acepta cualquier par de operandos con el MISMO
    // typeKey. Dos structs lo cumplen, asi que la comparacion salia valida, bajaba a un nodo
    // `Binary` corriente, y en el backend `applyBinaryOperation` terminaba llamando a
    // `LLVMBuildICmp` sobre un agregado -- `icmp eq [24 x i8]`, que no es una instruccion legal.
    // El defecto no era el backend: era que la semantica habia dicho que si.
    //
    // LA SEMANTICA QUE SE ELIGE ES LA QUE YA EXISTE. No se inventa una segunda: `==` sobre
    // structs es exactamente `Struct.Equals`, o sea comparacion bit a bit de cada hoja escalar
    // declarada, recursiva, SIN padding. Se registra el mismo `MethodCoreOperationKind` y el
    // lowering distingue una llamada `.Equals` de un operador por la clase del nodo de sintaxis.
    if (!isComparison(operation) || (!typeKeyIsStruct(left.typeKey) && !typeKeyIsStruct(right.typeKey)))
    {
        return false;
    }
    if (left.typeKey != right.typeKey)
    {
        diagnostics.report(diagnostics::DiagnosticId::InvalidOperand, diagnostics::DiagnosticSeverity::Error,
                           expression->range(),
                           "cannot compare '" + left.typeKey + "' with '" + right.typeKey +
                               "': a struct compares only against its own type");
        return true;
    }
    if (operation != TokenKind::EqualEqual && operation != TokenKind::BangEqual)
    {
        // ORDENAR no es comparar por igualdad. Un struct no tiene orden natural: sus campos
        // no dicen cual pesa mas, y adivinarlo --orden de declaracion, por ejemplo-- daria una
        // respuesta estable y arbitraria, que es la peor clase. C tampoco ordena structs.
        diagnostics.report(diagnostics::DiagnosticId::InvalidOperand, diagnostics::DiagnosticSeverity::Error,
                           expression->range(),
                           "struct '" + left.typeKey +
                               "' supports only '==' and '!=': there is no ordering "
                               "over its fields; declare your own comparison if you need one");
        return true;
    }
    // EN: X2. C++ defines no implicit equality for a class: `a == b` and `a != b` on a C++ record need its own
    //     operator (declared, inherited, or `!=` rewritten from `==`), which the overload lookup already tried.
    //     Comparing its bytes would ignore padding, pointers it owns and its own semantics.
    // ES: X2. C++ no define igualdad implicita para una clase: `==`/`!=` sobre un record C++ requieren su propio
    //     operador, que la busqueda de sobrecargas ya intento. Comparar sus bytes ignoraria su semantica.
    for (const ExpressionResult* operand : {&left, &right})
    {
        const auto ordinal = nameLookup_ != nullptr && operand->typeKey.starts_with("type:")
                                 ? nameLookup_->typeOrdinalForIdentity(std::string_view(operand->typeKey).substr(5))
                                 : std::nullopt;
        const auto* imported = ordinal ? nameLookup_->cppImportedType(*ordinal) : nullptr;
        if (imported == nullptr || imported->origin != CppImportedTypeOrigin::CppRecord)
        {
            continue;
        }
        diagnostics.report(diagnostics::DiagnosticId::InvalidOperand, diagnostics::DiagnosticSeverity::Error,
                           expression->range(),
                           "C++ type '" + imported->identity.fullyQualifiedName() + "' has no operator" +
                               (operation == TokenKind::EqualEqual ? "==" : "!=") +
                               " for these operands; C++ defines no implicit equality for a class: declare one in C++, "
                               "or compare its fields");
        return true;
    }
    if (!aggregateAllowsSynthesizedMember(left.typeKey, "Equals"))
    {
        diagnostics.report(
            diagnostics::DiagnosticId::InvalidOperand, diagnostics::DiagnosticSeverity::Error, expression->range(),
            "record '" + left.typeKey + "' does not derive Equality; add derive(Equality) or declare operator ==");
        return true;
    }
    if (aggregateIsUnion(left.typeKey))
    {
        // La misma razon que rechaza `union.Equals(...)`: solo un miembro esta vivo y nada en
        // el valor dice cual. Se repite el contrato en vez de dejarlo pasar por otra puerta.
        diagnostics.report(diagnostics::DiagnosticId::InvalidOperand, diagnostics::DiagnosticSeverity::Error,
                           expression->range(),
                           "union '" + left.typeKey +
                               "' cannot be compared with '==' or '!=': only one "
                               "member of a union is live at a time, so comparing every field would be "
                               "meaningless; declare your own comparison");
        return true;
    }
    std::string unsupportedReason;
    if (!aggregateSupportsSynthesizedMember(left.typeKey, "Equals", unsupportedReason))
    {
        diagnostics.report(diagnostics::DiagnosticId::InvalidOperand, diagnostics::DiagnosticSeverity::Error,
                           expression->range(), unsupportedReason);
        return true;
    }
    coreBindings_.push_back(MethodCoreBinding{MethodCoreOperationKind::StructEquals, expression, methodMemberOrdinal,
                                              scopeOrdinal, "builtin:bool", left.typeKey, false, std::nullopt,
                                              std::nullopt});
    result.typeKey = "builtin:bool";
    result.valid = true;
    result.assignable = false;
    return true;
}

std::optional<std::size_t> ProjectMethodBodyModel::binaryFlowStorageKey(const ast::AstNode* syntax,
                                                                        std::size_t scopeOrdinal) const
{
    if (syntax == nullptr || syntax->kind() != ast::AstNodeKind::IdentifierExpression)
    {
        return std::nullopt;
    }
    const std::optional<ScopeName> name = lookupScopeName(scopeOrdinal, syntax->text());
    if (!name.has_value() || (name->kind != ScopeNameKind::Local && name->kind != ScopeNameKind::Parameter))
    {
        return std::nullopt;
    }
    return name->semanticOrdinal * 2U + (name->kind == ScopeNameKind::Parameter ? 1U : 0U);
}

std::optional<std::int64_t>
ProjectMethodBodyModel::binarySignedConstant(const std::optional<ProjectIntegerConstant>& constant)
{
    if (!constant.has_value() || constant->value > static_cast<std::uint64_t>(std::numeric_limits<std::int64_t>::max()))
    {
        return std::nullopt;
    }
    const std::int64_t magnitude = static_cast<std::int64_t>(constant->value);
    return constant->isNegative ? -magnitude : magnitude;
}

void ProjectMethodBodyModel::refineBinaryIntegerRange(OwnershipFlowSnapshot& edge, std::size_t key,
                                                      std::optional<std::int64_t> minimum,
                                                      std::optional<std::int64_t> maximum, bool excludesZero)
{
    OwnershipFlowStorageFacts* facts = mutableSnapshotStorageFacts(edge, key);
    if (facts == nullptr)
    {
        return;
    }
    if (!facts->integerRange.has_value())
    {
        facts->integerRange.emplace();
    }
    OwnershipFlowIntegerRange& range = *facts->integerRange;
    if (minimum.has_value())
    {
        range.minimum = range.minimum.has_value() ? std::max(*range.minimum, *minimum) : minimum;
    }
    if (maximum.has_value())
    {
        range.maximum = range.maximum.has_value() ? std::min(*range.maximum, *maximum) : maximum;
    }
    range.excludesZero = range.excludesZero || excludesZero || (range.minimum.has_value() && *range.minimum > 0) ||
                         (range.maximum.has_value() && *range.maximum < 0);
}

void ProjectMethodBodyModel::publishBinaryNullFlow(ConditionFlowStates& flow, bool& published,
                                                   const ast::AstNode* expression, TokenKind operation,
                                                   std::size_t scopeOrdinal) const
{
    const bool leftNull =
        expression->first() != nullptr && expression->first()->kind() == ast::AstNodeKind::NullLiteralExpression;
    const bool rightNull =
        expression->second() != nullptr && expression->second()->kind() == ast::AstNodeKind::NullLiteralExpression;
    if ((operation != TokenKind::EqualEqual && operation != TokenKind::BangEqual) || leftNull == rightNull)
    {
        return;
    }
    const std::optional<std::size_t> key =
        binaryFlowStorageKey(leftNull ? expression->second() : expression->first(), scopeOrdinal);
    if (!key.has_value())
    {
        return;
    }
    OwnershipFlowSnapshot& nonNull = operation == TokenKind::BangEqual ? flow.whenTrue : flow.whenFalse;
    OwnershipFlowSnapshot& nullEdge = operation == TokenKind::BangEqual ? flow.whenFalse : flow.whenTrue;
    if (OwnershipFlowStorageFacts* facts = mutableSnapshotStorageFacts(nonNull, *key); facts != nullptr)
    {
        facts->nonNull = true;
    }
    if (OwnershipFlowStorageFacts* facts = mutableSnapshotStorageFacts(nullEdge, *key); facts != nullptr)
    {
        facts->nonNull = false;
    }
    published = true;
}

void ProjectMethodBodyModel::publishBinaryIntegerFlow(ConditionFlowStates& flow, bool& published,
                                                      const ast::AstNode* expression, const ExpressionResult& left,
                                                      const ExpressionResult& right, TokenKind operation,
                                                      std::size_t scopeOrdinal) const
{
    std::optional<std::size_t> integerKey = binaryFlowStorageKey(expression->first(), scopeOrdinal);
    std::optional<std::int64_t> constant = binarySignedConstant(right.integerConstant);
    TokenKind relation = operation;
    if (!integerKey.has_value())
    {
        integerKey = binaryFlowStorageKey(expression->second(), scopeOrdinal);
        constant = binarySignedConstant(left.integerConstant);
        if (relation == TokenKind::Less)
        {
            relation = TokenKind::Greater;
        }
        else if (relation == TokenKind::LessEqual)
        {
            relation = TokenKind::GreaterEqual;
        }
        else if (relation == TokenKind::Greater)
        {
            relation = TokenKind::Less;
        }
        else if (relation == TokenKind::GreaterEqual)
        {
            relation = TokenKind::LessEqual;
        }
    }
    if (!integerKey.has_value() || !constant.has_value())
    {
        return;
    }
    const std::int64_t value = *constant;
    switch (relation)
    {
    case TokenKind::EqualEqual:
        refineBinaryIntegerRange(flow.whenTrue, *integerKey, value, value, value != 0);
        if (value == 0)
        {
            refineBinaryIntegerRange(flow.whenFalse, *integerKey, {}, {}, true);
        }
        break;
    case TokenKind::BangEqual:
        if (value == 0)
        {
            refineBinaryIntegerRange(flow.whenTrue, *integerKey, {}, {}, true);
        }
        refineBinaryIntegerRange(flow.whenFalse, *integerKey, value, value, value != 0);
        break;
    case TokenKind::Less:
        if (value != std::numeric_limits<std::int64_t>::min())
        {
            refineBinaryIntegerRange(flow.whenTrue, *integerKey, {}, value - 1, value <= 0);
        }
        refineBinaryIntegerRange(flow.whenFalse, *integerKey, value, {}, value > 0);
        break;
    case TokenKind::LessEqual:
        refineBinaryIntegerRange(flow.whenTrue, *integerKey, {}, value, value < 0);
        if (value != std::numeric_limits<std::int64_t>::max())
        {
            refineBinaryIntegerRange(flow.whenFalse, *integerKey, value + 1, {}, value >= 0);
        }
        break;
    case TokenKind::Greater:
        if (value != std::numeric_limits<std::int64_t>::max())
        {
            refineBinaryIntegerRange(flow.whenTrue, *integerKey, value + 1, {}, value >= 0);
        }
        refineBinaryIntegerRange(flow.whenFalse, *integerKey, {}, value, value < 0);
        break;
    case TokenKind::GreaterEqual:
        refineBinaryIntegerRange(flow.whenTrue, *integerKey, value, {}, value > 0);
        if (value != std::numeric_limits<std::int64_t>::min())
        {
            refineBinaryIntegerRange(flow.whenFalse, *integerKey, {}, value - 1, value <= 0);
        }
        break;
    default:
        return;
    }
    published = true;
}

bool ProjectMethodBodyModel::analyzeBinaryComparison(ExpressionResult& result, const ast::AstNode* expression,
                                                     const ExpressionResult& left, const ExpressionResult& right,
                                                     TokenKind operation, std::size_t scopeOrdinal,
                                                     diagnostics::DiagnosticEngine& diagnostics)
{
    if (!isComparison(operation))
    {
        return false;
    }
    const bool referenceCompatible = classifyImplicit(left.typeKey, right.typeKey, left.integerConstant).exists() ||
                                     classifyImplicit(right.typeKey, left.typeKey, right.integerConstant).exists();
    const auto leftEnum = cppImportedCEnumUnderlying(nameLookup_, left.typeKey);
    const auto rightEnum = cppImportedCEnumUnderlying(nameLookup_, right.typeKey);
    const bool compatibleCEnum =
        (leftEnum || rightEnum) &&
        ProjectTypeConversion::commonNumericType(leftEnum.value_or(left.typeKey), rightEnum.value_or(right.typeKey),
                                                 left.integerConstant, right.integerConstant)
            .has_value();
    const bool compatible = left.typeKey == right.typeKey || compatibleCEnum ||
                            ProjectTypeConversion::commonNumericType(left.typeKey, right.typeKey, left.integerConstant,
                                                                     right.integerConstant)
                                .has_value() ||
                            referenceCompatible;
    if (!compatible)
    {
        diagnostics.report(diagnostics::DiagnosticId::InvalidOperand, diagnostics::DiagnosticSeverity::Error,
                           expression->range(), "comparison operands have incompatible Stage 34 types");
        return true;
    }
    result.typeKey = "builtin:bool";
    result.valid = true;
    // EN: T08-D12. NativeSharp's comparison stays; a C operand in an `int`/`uint` comparison widened to `long`
    //     gets the explicit correction.
    // ES: T08-D12. Se conserva la comparacion de NativeSharp; un operando C en una comparacion `int`/`uint`
    //     ampliada a `long` recibe la correccion explicita.
    if ((left.cppCOrigin || right.cppCOrigin) &&
        method_body_detail::cIntUintWidensToLong(left.typeKey, right.typeKey,
                                                 ProjectTypeConversion::commonNumericType(left.typeKey, right.typeKey,
                                                                                          left.integerConstant,
                                                                                          right.integerConstant)))
    {
        diagnostics.report(diagnostics::DiagnosticId::CppInteropDiagnostic, diagnostics::DiagnosticSeverity::Warning,
                           expression->range(),
                           method_body_detail::cIntUintDivergenceMessage(true, left.typeKey == "builtin:int"));
    }
    // T03-F05. Publish facts on both truth edges. These are deliberately limited to
    // named locals/parameters: fields and properties can be changed through aliases or
    // calls, while a named value has a stable storage key that joins can reason about.
    ConditionFlowStates flow{captureOwnershipFlow(), captureOwnershipFlow()};
    bool published = false;
    publishBinaryNullFlow(flow, published, expression, operation, scopeOrdinal);
    publishBinaryIntegerFlow(flow, published, expression, left, right, operation, scopeOrdinal);
    if (published)
    {
        conditionFlowBySyntax_.insert_or_assign(expression, std::move(flow));
    }
    return true;
}

bool ProjectMethodBodyModel::analyzeShiftBinary(ExpressionResult& result, const ast::AstNode* expression,
                                                const ExpressionResult& left, const ExpressionResult& right,
                                                TokenKind operation, diagnostics::DiagnosticEngine& diagnostics) const
{
    // A shift is not a symmetric arithmetic operator, and treating it as one was the bug. Its
    // result type is the LEFT operand's promoted type; the right operand only has to be integral
    // and contributes nothing to the type.
    //
    // Running it through commonNumericType asked instead for a type BOTH sides convert to. For
    // `1u << 28` -- uint on the left, an int literal on the right -- there is no integral type
    // both reach, so the search fell through to the preference table and landed on the first
    // entry both do reach: `builtin:double`. The result was that the perfectly ordinary line
    //
    //     uint v = 1u << 28;
    //
    // failed with "cannot initialize local 'v' of type 'builtin:uint' from 'builtin:double'",
    // a diagnostic that gives no hint whatsoever where the double came from. The same wrong rule
    // is why a shift over a type narrower than int failed as well: `(int)(someUshort >> 8)` has
    // to be int, the promoted left type, not something common to a ushort and an int literal.
    if (!isShift(operation))
    {
        return false;
    }
    const auto leftCEnum = cppImportedCEnumUnderlying(nameLookup_, left.typeKey);
    const auto rightCEnum = cppImportedCEnumUnderlying(nameLookup_, right.typeKey);
    const std::string leftType = leftCEnum.value_or(left.typeKey);
    const std::string rightType = rightCEnum.value_or(right.typeKey);
    if (!ProjectTypeConversion::isIntegral(leftType) || !ProjectTypeConversion::isIntegral(rightType) ||
        leftType == "builtin:bool" || rightType == "builtin:bool")
    {
        diagnostics.report(diagnostics::DiagnosticId::InvalidOperand, diagnostics::DiagnosticSeverity::Error,
                           expression->range(), "shift operands must be integral in Stage 34");
        return true;
    }
    result.typeKey = shiftResultType(leftType);
    result.valid = true;
    return true;
}

bool ProjectMethodBodyModel::analyzePointerArithmetic(ExpressionResult& result, const ast::AstNode* expression,
                                                      const ExpressionResult& left, const ExpressionResult& right,
                                                      TokenKind operation, std::size_t methodMemberOrdinal,
                                                      std::size_t scopeOrdinal,
                                                      diagnostics::DiagnosticEngine& diagnostics)
{
    // CC1 fase 4D -- aritmetica de punteros. VA ANTES de la rama aritmetica, y el orden importa:
    // `commonNumericType` no conoce los punteros, asi que si esto fuera despues, `p + 1` ya habria
    // muerto en "binary operator requires compatible numeric operands".
    //
    // Lo que se acepta, y nada mas: `p + i`, `i + p`, `p - i` y `p - q` con q del mismo tipo. No se
    // acepta `p + q` (sumar dos direcciones no significa nada), ni multiplicar o dividir punteros,
    // ni aritmetica sobre `void*` -- un paso de tamano cero no es un paso.
    //
    // POR QUE ESTO IMPORTA MAS DE LO QUE PARECE: `p[i]` ya funcionaba (RawElement) y `*(p + i)` no
    // compilaba. Son la misma direccion escrita de dos formas, y el nivel crudo de este lenguaje
    // existe justamente para expresar formas de C, donde la segunda es tan comun como la primera.
    // La fixture c12 comprueba que las dos dan el MISMO valor, que es la unica manera de fijar que
    // siguen siendo la misma cosa.
    const bool leftIsPointer = left.valid && left.typeKey.ends_with("*");
    const bool rightIsPointer = right.valid && right.typeKey.ends_with("*");
    const bool plus = operation == lexer::TokenKind::Plus;
    const bool minus = operation == lexer::TokenKind::Minus;
    if ((!leftIsPointer && !rightIsPointer) || (!plus && !minus))
    {
        return false;
    }
    const bool bothPointers = leftIsPointer && rightIsPointer;
    const std::string pointerTypeKey = leftIsPointer ? left.typeKey : right.typeKey;
    const std::string element = pointerTypeKey.substr(0, pointerTypeKey.size() - 1);
    if (element == "builtin:void")
    {
        diagnostics.report(diagnostics::DiagnosticId::InvalidOperand, diagnostics::DiagnosticSeverity::Error,
                           expression->range(),
                           "pointer arithmetic requires a pointer to a sized type; 'void*' has no element size");
        return true;
    }
    if (nameLookup_ && element.starts_with("type:") && !element.ends_with("*"))
    {
        const auto ordinal = nameLookup_->typeOrdinalForIdentity(std::string_view(element).substr(5));
        const auto* imported = ordinal ? nameLookup_->cppImportedType(*ordinal) : nullptr;
        if (imported && imported->isIncomplete &&
            (imported->origin == CppImportedTypeOrigin::CStruct || imported->origin == CppImportedTypeOrigin::CUnion))
        {
            diagnostics.report(diagnostics::DiagnosticId::IncompleteType, diagnostics::DiagnosticSeverity::Error,
                               expression->range(),
                               "pointer arithmetic requires a complete C type; '" +
                                   imported->identity.fullyQualifiedName() + "' has no element size");
            return true;
        }
    }
    if (bothPointers)
    {
        // Diferencia. Solo entre punteros del MISMO tipo: restar direcciones de tipos
        // distintos no tiene un paso con el que dividir.
        if (!minus || left.typeKey != right.typeKey)
        {
            diagnostics.report(diagnostics::DiagnosticId::InvalidOperand, diagnostics::DiagnosticSeverity::Error,
                               expression->range(),
                               minus ? "pointer difference requires both operands to have the same pointer type"
                                     : "two pointers cannot be added; only pointer +/- integer and pointer - "
                                       "pointer are defined");
            return true;
        }
        // Con signo: q - p puede ser negativo. `nint` es del ancho del puntero, que es
        // exactamente el rango que la diferencia puede alcanzar.
        result.typeKey = "builtin:nint";
    }
    else
    {
        const std::string& offsetTypeKey = leftIsPointer ? right.typeKey : left.typeKey;
        if (!ProjectTypeConversion::isIntegral(offsetTypeKey) || offsetTypeKey == "builtin:bool")
        {
            diagnostics.report(diagnostics::DiagnosticId::InvalidOperand, diagnostics::DiagnosticSeverity::Error,
                               expression->range(), "pointer arithmetic requires an integral offset");
            return true;
        }
        // `i - p` no existe: restarle una direccion a un entero no significa nada.
        if (minus && !leftIsPointer)
        {
            diagnostics.report(diagnostics::DiagnosticId::InvalidOperand, diagnostics::DiagnosticSeverity::Error,
                               expression->range(),
                               "an integer minus a pointer is not defined; write pointer - integer");
            return true;
        }
        result.typeKey = pointerTypeKey;
        const ExpressionResult& sourcePointer = leftIsPointer ? left : right;
        result.pointerPointeeReadonly = sourcePointer.pointerPointeeReadonly;
        result.pointerPointeeVolatile = sourcePointer.pointerPointeeVolatile;
        result.pointerLevelQualifiers = sourcePointer.pointerLevelQualifiers;
        // T19-002: `p + i` still points to atomic storage. / `p + i` sigue apuntando a almacenamiento atomico.
        result.cppPointerPointeeAtomic = sourcePointer.cppPointerPointeeAtomic;
        result.cppAtomicPointeeHoldsVolatile = sourcePointer.cppAtomicPointeeHoldsVolatile;
        result.cppVolatilePointeeContract = sourcePointer.cppVolatilePointeeContract;
        result.cppVolatilePointeeMicrosoft = sourcePointer.cppVolatilePointeeMicrosoft;
        result.pointerNullable = sourcePointer.pointerNullable;
        result.pointerHasProvenance = sourcePointer.pointerHasProvenance;
        // An element offset is a multiple of the element stride. Keep only the
        // alignment proven by both the source and that stride for C volatile aliases.
        result.pointerKnownAlignment = method_body_detail::cppVolatilePointerArithmeticAlignment(
            sourcePointer.cppVolatilePointeeContract, sourcePointer.pointerKnownAlignment, element);
        // EN: T08-D13. The element stride keeps the contract's alignment (C assumes `p + i` is as aligned as `p`).
        // ES: T08-D13. El paso del elemento conserva la alineacion del contrato (C supone `p + i` tan alineado como p).
        result.cppVolatilePointeeAlignment = method_body_detail::cppVolatilePointerArithmeticAlignment(
            sourcePointer.cppVolatilePointeeContract, sourcePointer.cppVolatilePointeeAlignment, element);
        result.pointerAddressSpace = sourcePointer.pointerAddressSpace;
        // EN: LKF-324: the sentinel mark used to survive any offset, so `end - 1`, which points back
        //     at the last element, could not be dereferenced. The mark stays only when the offset is
        //     a constant that does not move back (zero or forward); any other offset clears it, as
        //     for every raw pointer whose position is not tracked.
        // ES: LKF-324: la marca de centinela sobrevivía a cualquier desplazamiento, así que
        //     `end - 1`, que vuelve al último elemento, no podía desreferenciarse. La marca queda solo
        //     si el desplazamiento es una constante que no retrocede (cero o hacia delante); otro
        //     desplazamiento la quita, como en todo puntero crudo cuya posición no se sigue.
        const ExpressionResult& offset = leftIsPointer ? right : left;
        const bool movesBack = !offset.integerConstant.has_value() ||
                               (offset.integerConstant->value != 0 && (offset.integerConstant->isNegative != minus));
        result.onePastEndPointer = sourcePointer.onePastEndPointer && !movesBack;
    }
    MethodCoreBinding binding;
    binding.kind = MethodCoreOperationKind::PointerArithmetic;
    binding.syntax = expression;
    binding.methodMemberOrdinal = methodMemberOrdinal;
    binding.scopeOrdinal = scopeOrdinal;
    binding.resultTypeKey = result.typeKey;
    binding.elementTypeKey = element;
    coreBindings_.push_back(std::move(binding));
    result.valid = true;
    return true;
}

// EN: OP1. An operator expression whose operand is an imported C/C++ type falls back to the built-in operator
//     when no C/C++ operator is a candidate, and then only said that the operands are not numeric. A C/C++
//     operator that the header declares but NativeSharp cannot import is kept as a deferred candidate of the
//     expression, as for a call; each one becomes a note with its reason and its declaration. When there is
//     none, a note says that no C/C++ operator was imported for the operand types, which separates a
//     declaration that was never found from one that was rejected.
std::vector<std::string>
ProjectMethodBodyModel::cppOperatorImportNotes(const ast::AstNode* expression, const ExpressionResult& left,
                                               const ExpressionResult& right, bool includeMissing,
                                               std::optional<std::size_t> consumerProject) const
{
    std::vector<std::string> notes;
    if (namespaceFunctionModel_ != nullptr)
    {
        auto appendDeferredNotes =
            [&](std::span<const interop::CppDeferredFunctionCandidate> candidates, bool requireSyntaxMatch)
        {
            for (const auto& deferred : candidates)
            {
                const auto& name = deferred.declaration->name;
                if (deferred.directCall || (requireSyntaxMatch && deferred.syntax != expression) ||
                    deferred.reason.empty() || !name.starts_with("operator"))
                {
                    continue;
                }
                std::string signature;
                for (const auto& parameter : deferred.declaration->parameters)
                {
                    signature += (signature.empty() ? "" : ", ") + parameter.typeSpelling;
                }
                notes.push_back("C/C++ operator '" + deferred.declaration->qualifiedName + "(" + signature +
                                ")' cannot be imported: " + deferred.reason);
                if (deferred.declaration->location)
                {
                    notes.push_back("'" + deferred.declaration->qualifiedName + "' is declared at " +
                                    interop::describeCppSourcePoint(*deferred.declaration->location));
                }
            }
        };
        appendDeferredNotes(namespaceFunctionModel_->cppDeferredFunctionsFor(expression), true);
        if (notes.empty() && expression != nullptr && consumerProject.has_value())
        {
            std::string_view spelling;
            switch (expression->tokenKind())
            {
            case lexer::TokenKind::Plus:
                spelling = "+";
                break;
            case lexer::TokenKind::Minus:
                spelling = "-";
                break;
            case lexer::TokenKind::Star:
                spelling = "*";
                break;
            case lexer::TokenKind::Slash:
                spelling = "/";
                break;
            case lexer::TokenKind::Percent:
                spelling = "%";
                break;
            case lexer::TokenKind::Amp:
                spelling = "&";
                break;
            case lexer::TokenKind::Pipe:
                spelling = "|";
                break;
            case lexer::TokenKind::Caret:
                spelling = "^";
                break;
            case lexer::TokenKind::Tilde:
                spelling = "~";
                break;
            case lexer::TokenKind::Bang:
                spelling = "!";
                break;
            case lexer::TokenKind::LessLess:
                spelling = "<<";
                break;
            case lexer::TokenKind::GreaterGreater:
                spelling = ">>";
                break;
            case lexer::TokenKind::EqualEqual:
                spelling = "==";
                break;
            case lexer::TokenKind::BangEqual:
                spelling = "!=";
                break;
            case lexer::TokenKind::Less:
                spelling = "<";
                break;
            case lexer::TokenKind::LessEqual:
                spelling = "<=";
                break;
            case lexer::TokenKind::Greater:
                spelling = ">";
                break;
            case lexer::TokenKind::GreaterEqual:
                spelling = ">=";
                break;
            case lexer::TokenKind::PlusPlus:
                spelling = "++";
                break;
            case lexer::TokenKind::MinusMinus:
                spelling = "--";
                break;
            default:
                break;
            }
            if (!spelling.empty())
            {
                const std::string opName = "operator" + std::string(spelling);
                appendDeferredNotes(namespaceFunctionModel_->cppDeferredOperatorsFor(*consumerProject, opName), false);
            }
        }
    }
    if (!notes.empty() || !includeMissing || nameLookup_ == nullptr)
    {
        return notes;
    }
    std::vector<std::string> cppOperands;
    for (const ExpressionResult* operand : {&left, &right})
    {
        if (!operand->valid || !operand->typeKey.starts_with("type:"))
        {
            continue;
        }
        const auto ordinal = nameLookup_->typeOrdinalForIdentity(std::string_view(operand->typeKey).substr(5));
        const auto* imported = ordinal ? nameLookup_->cppImportedType(*ordinal) : nullptr;
        if (imported != nullptr &&
            std::find(cppOperands.begin(), cppOperands.end(), operand->typeKey) == cppOperands.end())
        {
            cppOperands.push_back(operand->typeKey);
        }
    }
    for (const auto& typeKey : cppOperands)
    {
        notes.push_back("no C/C++ operator for this expression was imported for the operand type '" +
                        typeKey.substr(5) + "'");
    }
    return notes;
}

bool ProjectMethodBodyModel::analyzeArithmeticBinary(ExpressionResult& result, const ast::AstNode* expression,
                                                     const ExpressionResult& left, const ExpressionResult& right,
                                                     TokenKind operation, std::size_t scopeOrdinal,
                                                     diagnostics::DiagnosticEngine& diagnostics) const
{
    if (!isArithmetic(operation))
    {
        return false;
    }
    const auto leftEnum = cppImportedCEnumUnderlying(nameLookup_, left.typeKey);
    const auto rightEnum = cppImportedCEnumUnderlying(nameLookup_, right.typeKey);
    std::optional<std::string> common = cppCEnumMixedUintInt(leftEnum, left.typeKey, rightEnum, right.typeKey)
                                            ? std::optional<std::string>{"builtin:uint"}
                                            : ProjectTypeConversion::commonNumericType(
                                                  leftEnum.value_or(left.typeKey), rightEnum.value_or(right.typeKey),
                                                  left.integerConstant, right.integerConstant);
    // MD1: C flag constants. In a bitwise operation (`flags & (FLAG_A | FLAG_B)`) a C/C++ constant whose
    //     value fits the integral type of the other operand takes that operand's (promoted) type, as an `int`
    //     literal would, instead of widening the operation through an unsigned C type. Every bit of the result is
    //     the one C computes, so nothing is lost; only `&`, `|` and `^` are relaxed.
    if (operation == TokenKind::Amp || operation == TokenKind::Pipe || operation == TokenKind::Caret)
    {
        for (const auto& [constantSide, otherSide, constantSyntax] :
             {std::tuple{&right, &left, expression->second()}, std::tuple{&left, &right, expression->first()}})
        {
            if (!ProjectTypeConversion::isIntegral(otherSide->typeKey) || otherSide->integerConstant.has_value() ||
                importedFlagConstant(namespaceFunctionModel_,
                                     otherSide == &left ? expression->first() : expression->second()))
            {
                continue;
            }
            const auto flags = importedFlagConstant(namespaceFunctionModel_, constantSyntax);
            if (!flags || !flags->imported)
            {
                continue;
            }
            const auto promoted = ProjectTypeConversion::commonNumericType(otherSide->typeKey, otherSide->typeKey);
            if (!promoted)
            {
                continue;
            }
            const unsigned width = integralBitWidth(*promoted);
            const std::uint64_t limit =
                isSignedIntegralType(*promoted) ? (integralMask(width) >> 1U) : integralMask(width);
            if (flags->bits > limit)
            {
                continue;
            }
            common = *promoted;
            break;
        }
    }
    // EN: L-059. As in C#, a user-defined implicit conversion of one operand to the other operand's numeric type
    //     makes the built-in operator applicable (`speed * ts` with `implicit operator float(Timestep)`); the HIR
    //     converts the operand through the same conversion.
    // ES: L-059. Como en C#, una conversion implicita de usuario de un operando al tipo numerico del otro hace
    //     aplicable el operador incorporado; la HIR convierte el operando con esa misma conversion.
    if (!common.has_value())
    {
        for (const auto& [operand, other] : {std::pair{&left, &right}, std::pair{&right, &left}})
        {
            if (ProjectTypeConversion::isNumeric(other->typeKey) && !ProjectTypeConversion::isNumeric(operand->typeKey))
            {
                if (const ProjectImplicitConversion conversion = classifyImplicit(operand->typeKey, other->typeKey);
                    conversion.exists() && conversion.userDefinedMemberOrdinal.has_value())
                {
                    common = other->typeKey;
                    break;
                }
            }
        }
    }
    // EN: L-059 residual. Two operands of user types (`ts + ts`) take the first predefined operator, in C#'s order
    //     int, uint, long, ulong, float, double, to whose type both convert implicitly with at least one user-defined
    //     conversion; that is the most specific one C# overload resolution picks (`float` before `double` for
    //     `implicit operator float`). The HIR converts both operands to it.
    // ES: L-059 residual. Dos operandos de tipos de usuario toman el primer operador predefinido, en el orden de C#,
    //     a cuyo tipo ambos se convierten implicitamente con al menos una conversion de usuario.
    if (!common.has_value() && !ProjectTypeConversion::isNumeric(left.typeKey) &&
        !ProjectTypeConversion::isNumeric(right.typeKey))
    {
        for (const std::string_view candidate :
             {"builtin:int", "builtin:uint", "builtin:long", "builtin:ulong", "builtin:float", "builtin:double"})
        {
            const ProjectImplicitConversion leftConversion = classifyImplicit(left.typeKey, std::string(candidate));
            const ProjectImplicitConversion rightConversion = classifyImplicit(right.typeKey, std::string(candidate));
            if (leftConversion.exists() && rightConversion.exists() &&
                (leftConversion.userDefinedMemberOrdinal.has_value() ||
                 rightConversion.userDefinedMemberOrdinal.has_value()))
            {
                common = std::string(candidate);
                break;
            }
        }
    }
    if (!common.has_value())
    {
        // OP1: an operand of an imported C/C++ type says why no C/C++ operator applied.
        const ClassMemberSymbol* callerSym =
            scopeOrdinal < scopes_.size() ? methodSymbol(scopes_[scopeOrdinal].methodMemberOrdinal) : nullptr;
        const std::optional<std::size_t> callerProject =
            (callerSym != nullptr && nameLookup_ != nullptr &&
             callerSym->declaringTypeOrdinal < nameLookup_->namedTypes().size())
                ? std::optional<std::size_t>(nameLookup_->namedTypes()[callerSym->declaringTypeOrdinal].projectOrdinal)
                : std::nullopt;
        diagnostics.reportStructured(diagnostics::DiagnosticId::InvalidOperand, diagnostics::DiagnosticSeverity::Error,
                                     expression->range(),
                                     "binary operator requires compatible numeric operands in Stage 34", {},
                                     cppOperatorImportNotes(expression, left, right, true, callerProject));
        return true;
    }
    result.typeKey = *common;
    result.valid = true;
    // EN: T08-D12. NativeSharp's arithmetic stays; a C operand in `int`/`uint` arithmetic widened to `long` gets
    //     the explicit correction.
    // ES: T08-D12. Se conserva la aritmetica de NativeSharp; un operando C en aritmetica `int`/`uint` ampliada a
    //     `long` recibe la correccion explicita.
    if ((left.cppCOrigin || right.cppCOrigin) &&
        method_body_detail::cIntUintWidensToLong(left.typeKey, right.typeKey, common))
    {
        diagnostics.report(diagnostics::DiagnosticId::CppInteropDiagnostic, diagnostics::DiagnosticSeverity::Warning,
                           expression->range(),
                           method_body_detail::cIntUintDivergenceMessage(false, left.typeKey == "builtin:int"));
    }
    // DIVISION POR CERO CON UNA CONSTANTE: se rechaza AQUI, en compilacion.
    //
    // POR QUE, y es la mitad que faltaba del arreglo de la division (doc 113). El contrato
    // (doc 110 §2.5) dice que `x / 0` es una TRAMPA, y desde ese arreglo lo es de verdad: el
    // bajador emite la guarda en el IR en vez de dejarselo al `idiv`. Pero cuando el divisor
    // es una constante CERO, el compilador ya sabe --en compilacion, sin ejecutar nada-- que
    // ese programa muere siempre. Lo que emitia era `br i1 false` hacia el bloque de trampa:
    // un fallo demostrado, compilado en silencio.
    //
    // Que se sepa y no se diga es la parte mala. Un diagnostico aqui convierte "tu programa
    // aborta cuando llegue a esa linea" en "tu programa no compila, y esta es la linea".
    //
    // SOLO ENTEROS. En coma flotante `x / 0.0` es INFINITO y `0.0 / 0.0` es NaN: los dos son
    // valores legitimos de IEEE 754 (doc 110 §2.6), no fallos, y rechazarlos seria romper el
    // contrato de arriba.
    //
    // Y SOLO CUANDO EL CERO ES CONSTANTE. Un divisor que sale de una variable no se toca: ahi
    // el compilador no sabe nada y la guarda en tiempo de ejecucion es la respuesta correcta.
    if ((operation == TokenKind::Slash || operation == TokenKind::Percent) &&
        ProjectIntegerEvaluator::isIntegerType(result.typeKey) &&
        divisorIsConstantZero(expression->second(), right, scopeOrdinal))
    {
        diagnostics.report(
            diagnostics::DiagnosticId::InvalidOperand, diagnostics::DiagnosticSeverity::Error, expression->range(),
            operation == TokenKind::Slash ? "division by the constant zero" : "remainder by the constant zero");
        result.valid = false;
        return true;
    }
    if ((operation == TokenKind::Slash || operation == TokenKind::Percent) &&
        ProjectIntegerEvaluator::isIntegerType(result.typeKey) && right.flowIntegerExcludesZero)
    {
        result.flowRuntimeCheckElided = true;
    }
    return true;
}

ProjectMethodBodyModel::ExpressionResult
ProjectMethodBodyModel::analyzeBinary(const ast::AstNode* expression, std::size_t methodMemberOrdinal,
                                      std::size_t scopeOrdinal, diagnostics::DiagnosticEngine& diagnostics)
{
    const TokenKind operation = expression->tokenKind();

    if (isLogical(operation))
    {
        return analyzeLogicalBinary(expression, methodMemberOrdinal, scopeOrdinal, diagnostics);
    }

    const ExpressionResult left =
        analyzeExpression(expression->first(), methodMemberOrdinal, scopeOrdinal, diagnostics);
    const ExpressionResult right =
        analyzeExpression(expression->second(), methodMemberOrdinal, scopeOrdinal, diagnostics);

    if (!left.valid || !right.valid)
    {
        return {};
    }

    ExpressionResult result;

    if (analyzeStringBinary(result, expression, left, right, operation, methodMemberOrdinal, scopeOrdinal))
    {
        return result;
    }
    if (analyzeOverloadedBinary(result, expression, left, right, operation, methodMemberOrdinal, scopeOrdinal,
                                diagnostics))
    {
        return result;
    }

    if (analyzePortableSimdBinary(result, expression, left, right, operation, diagnostics))
    {
        return result;
    }
    if (analyzeEnumBinary(result, expression, left, right, operation, diagnostics))
    {
        return result;
    }

    if (analyzeStructComparison(result, expression, left, right, operation, methodMemberOrdinal, scopeOrdinal,
                                diagnostics))
    {
        return result;
    }

    if (analyzeBinaryComparison(result, expression, left, right, operation, scopeOrdinal, diagnostics))
    {
        return result;
    }
    if (analyzeShiftBinary(result, expression, left, right, operation, diagnostics))
    {
        return result;
    }
    if (analyzePointerArithmetic(result, expression, left, right, operation, methodMemberOrdinal, scopeOrdinal,
                                 diagnostics))
    {
        return result;
    }
    if (analyzeArithmeticBinary(result, expression, left, right, operation, scopeOrdinal, diagnostics))
    {
        return result;
    }
    return result;
}
} // namespace nativesharp::frontend
