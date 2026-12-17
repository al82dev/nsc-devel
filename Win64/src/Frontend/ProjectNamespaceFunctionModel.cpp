#include "nativesharp/Frontend/ProjectNamespaceFunctionModel.h"
#include "Internal/FunctionLookupEnvironment.h"
#include "Internal/ProjectNamespaceFunctionWalkKind.h"
#include "Internal/ProjectNamespaceFunctionWalkWork.h"
#include "Internal/IndexShadowCheckSwitch.h"
#include "Internal/IndexShadowMismatch.h"
#include "Bodies/Support/IntegralConstantArithmetic.h"

#include "nativesharp/Diagnostics/DiagnosticEngine.h"
#include "nativesharp/Diagnostics/DiagnosticId.h"
#include "nativesharp/Diagnostics/DiagnosticSeverity.h"
#include "nativesharp/Frontend/ProjectIntegerEvaluator.h"
#include "nativesharp/Frontend/ProjectMemberModel.h"
#include "nativesharp/Frontend/ProjectGenericModel.h"
#include "nativesharp/Frontend/ProjectTypeConversion.h"
#include "nativesharp/Language/IterationSemantics.h"

#include <algorithm>
#include <cctype>
#include <functional>
#include <map>
#include <optional>
#include <string>
#include <string_view>
#include <tuple>
#include <unordered_map>
#include <unordered_set>
#include <utility>

namespace nativesharp::frontend
{
namespace
{
// EN: T10-016. Spelling of a NativeSharp operator token as it follows `operator` in a C++ declaration.
// ES: T10-016. Escritura de un token de operador NativeSharp tal como sigue a `operator` en C++.
std::string_view cppOperatorSpelling(lexer::TokenKind kind) noexcept
{
    switch (kind)
    {
    case lexer::TokenKind::Plus:
        return "+";
    case lexer::TokenKind::Minus:
        return "-";
    case lexer::TokenKind::Star:
        return "*";
    case lexer::TokenKind::Slash:
        return "/";
    case lexer::TokenKind::Percent:
        return "%";
    case lexer::TokenKind::Bang:
        return "!";
    case lexer::TokenKind::Tilde:
        return "~";
    case lexer::TokenKind::Amp:
        return "&";
    case lexer::TokenKind::Pipe:
        return "|";
    case lexer::TokenKind::Caret:
        return "^";
    case lexer::TokenKind::LessLess:
        return "<<";
    case lexer::TokenKind::GreaterGreater:
        return ">>";
    case lexer::TokenKind::EqualEqual:
        return "==";
    case lexer::TokenKind::BangEqual:
        return "!=";
    case lexer::TokenKind::Less:
        return "<";
    case lexer::TokenKind::LessEqual:
        return "<=";
    case lexer::TokenKind::Greater:
        return ">";
    case lexer::TokenKind::GreaterEqual:
        return ">=";
    // X2-08: a C++ prefix operator is demanded too. / Tambien se demanda un operador prefijo C++.
    case lexer::TokenKind::PlusPlus:
        return "++";
    case lexer::TokenKind::MinusMinus:
        return "--";
    default:
        return {};
    }
}

bool containsNamespaceGeneratorYield(const ast::AstNode* body)
{
    std::vector<const ast::AstNode*> pending{body};
    std::unordered_set<const ast::AstNode*> seen;
    while (!pending.empty())
    {
        const ast::AstNode* node = pending.back();
        pending.pop_back();
        if (node == nullptr || !seen.insert(node).second)
        {
            continue;
        }
        if (node->kind() == ast::AstNodeKind::LambdaExpression || node->kind() == ast::AstNodeKind::FunctionDeclaration)
        {
            continue;
        }
        if (node->kind() == ast::AstNodeKind::YieldReturnStatement ||
            node->kind() == ast::AstNodeKind::YieldBreakStatement)
        {
            return true;
        }
        pending.push_back(node->first());
        pending.push_back(node->second());
        pending.push_back(node->third());
        for (const ast::AstNode* child : node->children())
        {
            pending.push_back(child);
        }
    }
    return false;
}

// NS304-T08-F06: stable source identity for the extension binding index. Reusing the AST node
// pointer as a key is a textual cache that goes stale under incremental re-parses; the source
// location (file + begin offset) is the invalidation-stable identity.
std::uint64_t extensionSourceIdentity(const ast::AstNode* node) noexcept
{
    if (node == nullptr)
    {
        return 0U;
    }
    const SourceLocation begin = node->range().begin();
    return (static_cast<std::uint64_t>(begin.fileId().value()) << 32) | static_cast<std::uint64_t>(begin.offset());
}

sema::OwnershipKind ownershipKindFromSyntax(const ast::TypeSyntax* syntax) noexcept
{
    if (syntax == nullptr)
    {
        return sema::OwnershipKind::None;
    }
    switch (syntax->ownershipQualifier())
    {
    case ast::OwnershipQualifierSyntaxKind::None:
        return sema::OwnershipKind::None;
    case ast::OwnershipQualifierSyntaxKind::Owned:
        return sema::OwnershipKind::Owned;
    case ast::OwnershipQualifierSyntaxKind::Borrowed:
        return sema::OwnershipKind::Borrowed;
    }
    return sema::OwnershipKind::None;
}

std::string ownershipSignaturePrefix(sema::OwnershipKind ownership)
{
    switch (ownership)
    {
    case sema::OwnershipKind::None:
        return {};
    case sema::OwnershipKind::Owned:
        return "owned ";
    case sema::OwnershipKind::Borrowed:
        return "borrowed ";
    }
    return {};
}

ParameterPassKind parameterPassKind(const ast::AstNode& parameter) noexcept
{
    if (!parameter.auxiliaryText().starts_with("pass:"))
    {
        return ParameterPassKind::Value;
    }
    const std::string_view marker(parameter.auxiliaryText());
    const std::size_t end = marker.find('|');
    const std::string_view spelling =
        marker.substr(5, end == std::string_view::npos ? std::string_view::npos : end - 5);
    if (spelling == "ref")
    {
        return ParameterPassKind::Ref;
    }
    if (spelling == "out")
    {
        return ParameterPassKind::Out;
    }
    return ParameterPassKind::In;
}

bool declaresLifetime(const ast::AstNode& declaration, std::string_view name) noexcept
{
    return std::ranges::any_of(declaration.lifetimeParameters(),
                               [&](const ast::LifetimeParameterSyntax& parameter)
                               {
                                   return parameter.name == name;
                               });
}

bool lifetimeOutlives(std::span<const std::pair<std::string, std::string>> constraints, std::string_view longer,
                      std::string_view shorter)
{
    if (longer == shorter || longer == "static")
    {
        return true;
    }
    std::unordered_set<std::string> visited;
    std::vector<std::string> pending{std::string(longer)};
    while (!pending.empty())
    {
        std::string current = std::move(pending.back());
        pending.pop_back();
        if (!visited.insert(current).second)
        {
            continue;
        }
        for (const auto& [declaredLonger, declaredShorter] : constraints)
        {
            if (declaredLonger != current)
            {
                continue;
            }
            if (declaredShorter == shorter)
            {
                return true;
            }
            pending.push_back(declaredShorter);
        }
    }
    return false;
}

std::optional<std::pair<std::string, std::string>>
lifetimeCycle(std::span<const std::pair<std::string, std::string>> constraints)
{
    for (const auto& [longer, shorter] : constraints)
    {
        if (longer == shorter || lifetimeOutlives(constraints, shorter, longer))
        {
            return std::pair{longer, shorter};
        }
    }
    return std::nullopt;
}

std::string nameLookupKey(std::size_t projectOrdinal, std::string_view namespaceName, std::string_view name)
{
    return std::to_string(projectOrdinal) + "\x1f" + std::string(namespaceName) + "\x1f" + std::string(name);
}

std::string sanitizeSymbol(std::string value)
{
    for (char& character : value)
    {
        const unsigned char byte = static_cast<unsigned char>(character);
        if (std::isalnum(byte) == 0 && character != '_')
        {
            character = '_';
        }
    }
    return value;
}

std::string namespaceFunctionMangledName(const NamespaceFunctionSymbol& symbol)
{
    std::string result = "__nsc_function_" +
                         compilation::symbolFragmentForIdentityKey(symbol.moduleName + "::" + symbol.namespaceName) +
                         "__" + sanitizeSymbol(symbol.name);
    for (const MethodParameterSymbol& parameter : symbol.parameters)
    {
        if (parameter.ownership == sema::OwnershipKind::Owned)
        {
            result += "__owned";
        }
        else if (parameter.ownership == sema::OwnershipKind::Borrowed)
        {
            result += "__borrowed";
        }
        if (parameter.passKind != ParameterPassKind::Value)
        {
            result += "__" + std::string(parameterPassKindKeyword(parameter.passKind));
        }
        result += "__" + compilation::symbolFragmentForIdentityKey(parameter.typeKey);
    }
    if (symbol.isVariadic)
    {
        result += "__variadic";
    }
    if (symbol.isExternC)
    {
        result += "__extern_c";
    }
    return result;
}

std::string namespaceStateStorageName(const NamespaceStateSymbol& symbol)
{
    return "__nsc_state_" + compilation::symbolFragmentForIdentityKey(symbol.moduleName + "::" + symbol.namespaceName) +
           "__" + sanitizeSymbol(symbol.name);
}

bool isReferenceLikeStateType(std::string_view typeKey) noexcept
{
    return typeKey == "builtin:string" || ProjectTypeConversion::isPointer(typeKey) ||
           ProjectTypeConversion::isNativeArray(typeKey);
}

// EN: L-058. Resolves the names inside a namespace constant's initializer: a `const` integer state already
//     initialized (`HZ_MOUSE_BUTTON_LAST = HZ_MOUSE_BUTTON_8`), by simple name in the same namespace or qualified
//     with its namespace, and an enumerator (`Level.High`). Casts resolve their target type key.
// ES: L-058. Resuelve los nombres del inicializador de una constante de namespace: un estado `const` entero ya
//     inicializado (por nombre simple en el mismo namespace o calificado con su namespace) y un enumerador.
class NamespaceStateConstantResolver final : public ProjectConstantMemberResolver
{
public:
    NamespaceStateConstantResolver(const std::vector<NamespaceStateSymbol>& states, std::string namespaceName,
                                   const ProjectNameLookup& nameLookup, const ProjectMemberModel& memberModel)
        : states_(states), namespaceName_(std::move(namespaceName)), nameLookup_(nameLookup), memberModel_(memberModel)
    {
    }

    std::optional<ProjectIntegerValue> resolveDirectInteger(const ast::AstNode* syntax) const override
    {
        if (syntax == nullptr)
        {
            return std::nullopt;
        }
        if (syntax->kind() == ast::AstNodeKind::IdentifierExpression)
        {
            return state(namespaceName_, syntax->text());
        }
        if (syntax->kind() != ast::AstNodeKind::MemberExpression || syntax->first() == nullptr)
        {
            return std::nullopt;
        }
        std::string qualifier;
        for (const ast::AstNode* part = syntax->first(); part != nullptr; part = part->first())
        {
            if (part->kind() != ast::AstNodeKind::IdentifierExpression &&
                part->kind() != ast::AstNodeKind::MemberExpression)
            {
                return std::nullopt;
            }
            qualifier = qualifier.empty() ? part->text() : part->text() + "." + qualifier;
            if (part->kind() == ast::AstNodeKind::IdentifierExpression)
            {
                break;
            }
        }
        if (auto value = state(qualifier, syntax->text()))
        {
            return value;
        }
        // An enumerator: the qualifier names an enum type. / El calificador nombra un tipo enum.
        const std::size_t dot = qualifier.rfind('.');
        const std::string simple = dot == std::string::npos ? qualifier : qualifier.substr(dot + 1);
        for (std::size_t ordinal = 0; ordinal < nameLookup_.namedTypes().size(); ++ordinal)
        {
            const auto& type = nameLookup_.namedTypes()[ordinal];
            if (type.kind != NamedTypeDeclarationKind::Enum || type.identity.name() != simple)
            {
                continue;
            }
            for (const std::size_t member : memberModel_.findMembers(ordinal, syntax->text()))
            {
                const ClassMemberSymbol& symbol = memberModel_.members()[member];
                return ProjectIntegerValue{static_cast<std::uint64_t>(symbol.enumConstantValue), "builtin:int"};
            }
        }
        return std::nullopt;
    }

    std::optional<std::size_t> resolveConstantMember(const ast::AstNode*, std::optional<std::size_t>) const override
    {
        return std::nullopt;
    }

    bool describeConstantMember(std::size_t, bool&, std::int64_t&, std::string&, const ast::AstNode*&, std::string&,
                                std::optional<std::size_t>&) const override
    {
        return false;
    }

    std::string resolveTypeKey(const ast::TypeSyntax* typeSyntax) const override
    {
        return typeSyntax != nullptr ? memberModel_.canonicalTypeKey(typeSyntax, nameLookup_) : std::string{};
    }

private:
    std::optional<ProjectIntegerValue> state(std::string_view namespaceName, std::string_view name) const
    {
        for (const NamespaceStateSymbol& candidate : states_)
        {
            if (candidate.isConst && candidate.initializerKind == NamespaceStateInitializerKind::Integer &&
                candidate.name == name && candidate.namespaceName == namespaceName)
            {
                return ProjectIntegerValue{candidate.integerValue, candidate.declaredTypeKey};
            }
        }
        return std::nullopt;
    }

    const std::vector<NamespaceStateSymbol>& states_;
    std::string namespaceName_;
    const ProjectNameLookup& nameLookup_;
    const ProjectMemberModel& memberModel_;
};

std::optional<Stage37ConstantValue> evaluateNamespaceFloatingExpression(const ast::AstNode* node)
{
    using method_body_detail::Stage37ConstantKind;
    if (node == nullptr)
    {
        return std::nullopt;
    }
    if (node->kind() == ast::AstNodeKind::FloatingLiteralExpression)
    {
        const std::string_view text = node->text();
        const std::string type =
            !text.empty() && (text.back() == 'f' || text.back() == 'F') ? "builtin:float" : "builtin:double";
        return Stage37ConstantValue{Stage37ConstantKind::Floating, type, 0,
                                    normalizeFloatingConstant(node->floatingValue(), type), false};
    }
    if (node->kind() == ast::AstNodeKind::UnaryExpression &&
        (node->tokenKind() == lexer::TokenKind::Plus || node->tokenKind() == lexer::TokenKind::Minus))
    {
        auto value = evaluateNamespaceFloatingExpression(node->first());
        if (!value)
        {
            return std::nullopt;
        }
        if (node->tokenKind() == lexer::TokenKind::Minus)
        {
            value->floating = -value->floating;
        }
        return value;
    }
    if (node->kind() != ast::AstNodeKind::BinaryExpression)
    {
        return std::nullopt;
    }
    const auto left = evaluateNamespaceFloatingExpression(node->first());
    const auto right = evaluateNamespaceFloatingExpression(node->second());
    if (!left || !right)
    {
        return std::nullopt;
    }
    const std::string_view type =
        left->typeKey == "builtin:double" || right->typeKey == "builtin:double" ? "builtin:double" : "builtin:float";
    return evaluateStage37FloatingArithmetic(*left, *right, node->tokenKind(), type);
}

bool initializeNamespaceStateConstant(NamespaceStateSymbol& symbol,
                                      const ProjectConstantMemberResolver* resolver = nullptr)
{
    const ast::AstNode* initializer = symbol.initializerSyntax;
    if (initializer == nullptr)
    {
        symbol.initializerKind = NamespaceStateInitializerKind::Zero;
        return !symbol.isConst;
    }

    ProjectIntegerEvaluator integerEvaluator(resolver);
    // EN: L-039. A fixed array of numbers or booleans with a brace initializer of constants (`const float[4] LTC1 =
    //     { 1, 0, 0, (float)2e-05 };`, ltc_matrix.hpp) is constant data. Each element is a literal, a signed literal,
    //     a cast of one, or an integer constant expression; more elements than the array holds is an error, fewer
    //     leave the rest zero.
    // ES: L-039. Un arreglo fijo de numeros o booleanos con un inicializador de constantes entre llaves es dato
    //     constante. Cada elemento es un literal, un literal con signo, un cast de uno o una expresion entera
    //     constante; mas elementos que los del arreglo es un error, menos dejan el resto en cero.
    if (initializer->kind() == ast::AstNodeKind::AggregateInitializerExpression)
    {
        const std::optional<std::string> element = ProjectMemberModel::fixedArrayElementTypeKey(symbol.declaredTypeKey);
        const std::optional<std::uint64_t> count = ProjectMemberModel::fixedArrayCount(symbol.declaredTypeKey);
        if (!element || !count || initializer->children().size() > *count)
        {
            return false;
        }
        const bool floatingElement = *element == "builtin:float" || *element == "builtin:double";
        const bool booleanElement = *element == "builtin:bool";
        if (!floatingElement && !booleanElement && !ProjectTypeConversion::isIntegral(*element))
        {
            return false;
        }
        for (const ast::AstNode* value : initializer->children())
        {
            const ast::AstNode* operand = value;
            while (operand != nullptr && operand->kind() == ast::AstNodeKind::CastExpression)
            {
                operand = operand->first();
            }
            if (operand == nullptr)
            {
                return false;
            }
            double sign = 1.0;
            const ast::AstNode* magnitude = operand;
            if (magnitude->kind() == ast::AstNodeKind::UnaryExpression &&
                (magnitude->tokenKind() == lexer::TokenKind::Minus ||
                 magnitude->tokenKind() == lexer::TokenKind::Plus) &&
                magnitude->first() != nullptr)
            {
                if (magnitude->tokenKind() == lexer::TokenKind::Minus)
                {
                    sign = -1.0;
                }
                magnitude = magnitude->first();
            }
            if (booleanElement)
            {
                if (operand->kind() != ast::AstNodeKind::BooleanLiteralExpression)
                {
                    return false;
                }
                symbol.arrayIntegerValues.push_back(operand->text() == "true" ? 1U : 0U);
                continue;
            }
            if (floatingElement)
            {
                if (magnitude->kind() == ast::AstNodeKind::FloatingLiteralExpression)
                {
                    symbol.arrayFloatingValues.push_back(sign * magnitude->floatingValue());
                    continue;
                }
                if (magnitude->kind() == ast::AstNodeKind::IntegerLiteralExpression)
                {
                    symbol.arrayFloatingValues.push_back(sign * static_cast<double>(magnitude->integerValue()));
                    continue;
                }
                if (const auto value = evaluateNamespaceFloatingExpression(operand); value.has_value())
                {
                    if (*element == "builtin:float" && value->typeKey == "builtin:double")
                    {
                        return false;
                    }
                    symbol.arrayFloatingValues.push_back(value->floating);
                    continue;
                }
                return false;
            }
            const std::optional<ProjectIntegerValue> integer = integerEvaluator.evaluate(operand);
            if (!integer.has_value())
            {
                return false;
            }
            symbol.arrayIntegerValues.push_back(ProjectIntegerEvaluator::normalize(integer->bits, *element));
        }
        symbol.hasArrayInitializer = true;
        symbol.initializerKind = NamespaceStateInitializerKind::Zero;
        return true;
    }
    if (const std::optional<ProjectIntegerValue> value = integerEvaluator.evaluate(initializer);
        value.has_value() && ProjectTypeConversion::isIntegral(symbol.declaredTypeKey))
    {
        symbol.initializerKind = NamespaceStateInitializerKind::Integer;
        symbol.integerValue = ProjectIntegerEvaluator::normalize(value->bits, symbol.declaredTypeKey);
        return true;
    }

    // EN: L-022. A floating namespace constant may be a signed literal (`const float YAW = -90.0f;`, camera.h) or an
    //     integer constant (`const double K = -2;`): both are exact, as a class constant already allowed. Folding is
    //     Floating arithmetic is folded for constants; mutable state keeps its dynamic initialization path.
    // ES: L-022. Una constante flotante de namespace puede ser un literal con signo (`const float YAW = -90.0f;`,
    //     camera.h) o una constante entera (`const double K = -2;`): ambas son exactas, como ya lo permitia una
    //     constante de clase. La aritmetica flotante se pliega para constantes; el estado mutable sigue dinamico.
    const bool floatingState = symbol.declaredTypeKey == "builtin:float" || symbol.declaredTypeKey == "builtin:double";
    if (floatingState && symbol.isConst && initializer->kind() == ast::AstNodeKind::BinaryExpression)
    {
        if (const auto value = evaluateNamespaceFloatingExpression(initializer);
            value.has_value() && !(symbol.declaredTypeKey == "builtin:float" && value->typeKey == "builtin:double"))
        {
            symbol.initializerKind = NamespaceStateInitializerKind::Floating;
            symbol.floatingValue = value->floating;
            return true;
        }
    }
    if (floatingState && initializer->kind() == ast::AstNodeKind::UnaryExpression &&
        (initializer->tokenKind() == lexer::TokenKind::Minus || initializer->tokenKind() == lexer::TokenKind::Plus) &&
        initializer->first() != nullptr && initializer->first()->kind() == ast::AstNodeKind::FloatingLiteralExpression)
    {
        symbol.initializerKind = NamespaceStateInitializerKind::Floating;
        const double magnitude = initializer->first()->floatingValue();
        symbol.floatingValue = initializer->tokenKind() == lexer::TokenKind::Minus ? -magnitude : magnitude;
        return true;
    }
    if (floatingState)
    {
        if (const std::optional<ProjectIntegerValue> value = integerEvaluator.evaluate(initializer);
            value.has_value() && ProjectTypeConversion::isIntegral(value->typeKey))
        {
            symbol.initializerKind = NamespaceStateInitializerKind::Floating;
            symbol.floatingValue = value->typeKey == "builtin:ulong" || value->typeKey == "builtin:uint" ||
                                           value->typeKey == "builtin:ushort" || value->typeKey == "builtin:byte"
                                       ? static_cast<double>(static_cast<std::uint64_t>(value->bits))
                                       : static_cast<double>(static_cast<std::int64_t>(value->bits));
            return true;
        }
    }

    // EN: L-001, L-002. A string state may be a concatenation of string literals with `+` (the shader sources of
    //     hello_triangle.cpp, one literal per line), folded to one literal; a C string pointer state (`sbyte const*`,
    //     `byte const*`) may be initialized with a literal and then points at its NUL-terminated UTF-8 bytes.
    // ES: L-001, L-002. Un estado cadena puede ser una concatenacion de literales con `+` (los shaders de
    //     hello_triangle.cpp, un literal por linea), plegada en un literal; un estado puntero de cadena C (`sbyte
    //     const*`, `byte const*`) puede inicializarse con un literal y apunta a sus bytes UTF-8 con NUL.
    const bool stringState = symbol.declaredTypeKey == "builtin:string" || symbol.declaredTypeKey == "builtin:char*" ||
                             symbol.declaredTypeKey == "builtin:sbyte*" || symbol.declaredTypeKey == "builtin:byte*";
    if (stringState && (initializer->kind() == ast::AstNodeKind::StringLiteralExpression ||
                        (initializer->kind() == ast::AstNodeKind::BinaryExpression &&
                         initializer->tokenKind() == lexer::TokenKind::Plus)))
    {
        std::string folded;
        std::vector<const ast::AstNode*> pending{initializer};
        while (!pending.empty())
        {
            const ast::AstNode* node = pending.back();
            pending.pop_back();
            if (node == nullptr)
            {
                return false;
            }
            if (node->kind() == ast::AstNodeKind::StringLiteralExpression)
            {
                folded += node->text();
                continue;
            }
            if (node->kind() != ast::AstNodeKind::BinaryExpression || node->tokenKind() != lexer::TokenKind::Plus)
            {
                return false;
            }
            // Left operand first: pushed last. / Primero el operando izquierdo: se apila al final.
            pending.push_back(node->second());
            pending.push_back(node->first());
        }
        symbol.initializerKind = NamespaceStateInitializerKind::String;
        symbol.stringValue = std::move(folded);
        return true;
    }

    switch (initializer->kind())
    {
    case ast::AstNodeKind::FloatingLiteralExpression:
        if (symbol.declaredTypeKey != "builtin:float" && symbol.declaredTypeKey != "builtin:double")
        {
            return false;
        }
        symbol.initializerKind = NamespaceStateInitializerKind::Floating;
        symbol.floatingValue = initializer->floatingValue();
        return true;
    case ast::AstNodeKind::BooleanLiteralExpression:
        if (symbol.declaredTypeKey != "builtin:bool")
        {
            return false;
        }
        symbol.initializerKind = NamespaceStateInitializerKind::Boolean;
        symbol.booleanValue = initializer->tokenKind() == lexer::TokenKind::KwTrue;
        return true;
    case ast::AstNodeKind::StringLiteralExpression:
        if (symbol.declaredTypeKey != "builtin:string" && symbol.declaredTypeKey != "builtin:char*")
        {
            return false;
        }
        symbol.initializerKind = NamespaceStateInitializerKind::String;
        symbol.stringValue = initializer->text();
        return true;
    case ast::AstNodeKind::NullLiteralExpression:
        if (!isReferenceLikeStateType(symbol.declaredTypeKey))
        {
            return false;
        }
        symbol.initializerKind = NamespaceStateInitializerKind::Null;
        return true;
    case ast::AstNodeKind::DefaultValueExpression:
        symbol.initializerKind = NamespaceStateInitializerKind::Zero;
        return true;
    default:
        return false;
    }
}

std::string mergeKey(const NamespaceFunctionSymbol& symbol)
{
    return symbol.moduleName + "\x1f" + symbol.namespaceName + "\x1f" + symbol.signatureKey;
}

void reportPrevious(const NamespaceFunctionSymbol& previous, diagnostics::DiagnosticEngine& diagnostics)
{
    diagnostics.report(diagnostics::DiagnosticId::PreviousDeclaration, diagnostics::DiagnosticSeverity::Note,
                       previous.range,
                       "previous declaration of namespace function '" + previous.signatureKey + "' is here");
}

bool isExtensionDeclaration(const ast::AstNode& syntax) noexcept
{
    return syntax.auxiliaryText() == "nsc-extension" || syntax.auxiliaryText() == "nsc-extension-static" ||
           syntax.auxiliaryText().find("|nsc-extension-static") != std::string::npos ||
           syntax.auxiliaryText().find("nsc-meta:nsc-extension") != std::string::npos;
}

bool isStaticExtensionDeclaration(const ast::AstNode& syntax) noexcept
{
    return syntax.auxiliaryText() == "nsc-extension-static" ||
           syntax.auxiliaryText().find("|nsc-extension-static") != std::string::npos;
}

bool compatibleDeclarations(const NamespaceFunctionSymbol& symbol, const NamespaceFunctionDeclaration& declaration,
                            std::string_view returnTypeKey, sema::OwnershipKind returnOwnership,
                            std::string_view errorTypeKey) noexcept
{
    const ast::AstNode* syntax = declaration.syntax;
    return symbol.accessibility == declaration.accessibility && symbol.declaredTypeKey == returnTypeKey &&
           symbol.declaredOwnership == returnOwnership && symbol.declaredErrorTypeKey == errorTypeKey &&
           symbol.isReferenceReturn == syntax->isReference() && symbol.isVariadic == syntax->isVariadic() &&
           symbol.isExternC == (syntax->flag() || syntax->hasModifier(lexer::TokenKind::KwExtern)) &&
           symbol.isExportedC == syntax->hasModifier(lexer::TokenKind::KwExport) &&
           // Extension-ness is part of the declaration contract: merging an ordinary free
           // function with an extension declaration would make lookup depend on source order.
           symbol.isExtension == isExtensionDeclaration(*syntax);
}

using internal::FunctionLookupEnvironment;
using internal::WalkKind;
using internal::WalkWork;

std::vector<std::string> splitName(std::string_view name)
{
    std::vector<std::string> segments;
    std::size_t begin = 0;
    while (begin < name.size())
    {
        const std::size_t dot = name.find('.', begin);
        const std::size_t end = dot == std::string_view::npos ? name.size() : dot;
        if (end != begin)
        {
            segments.emplace_back(name.substr(begin, end - begin));
        }
        if (dot == std::string_view::npos)
        {
            break;
        }
        begin = dot + 1;
    }
    return segments;
}

std::string joinName(std::span<const std::string> segments)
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

std::optional<std::string> expressionName(const ast::AstNode* expression)
{
    if (expression == nullptr)
    {
        return std::nullopt;
    }
    std::vector<std::string_view> members;
    std::size_t outputSize = 0;
    const ast::AstNode* current = expression;
    while (current != nullptr && current->kind() == ast::AstNodeKind::MemberExpression)
    {
        if (current->first() == nullptr || current->text().empty())
        {
            return std::nullopt;
        }
        members.push_back(current->text());
        outputSize += current->text().size() + 1U;
        current = current->first();
    }
    if (current == nullptr || current->kind() != ast::AstNodeKind::IdentifierExpression || current->text().empty())
    {
        return std::nullopt;
    }

    outputSize += current->text().size();
    std::string result;
    result.reserve(outputSize);
    result += current->text();
    for (auto iterator = members.rbegin(); iterator != members.rend(); ++iterator)
    {
        result.push_back('.');
        result += *iterator;
    }
    return result;
}
} // namespace

bool ProjectNamespaceFunctionModel::setCppImportedFunctions(std::vector<NamespaceFunctionSymbol> functions,
                                                            std::string& error)
{
    if (built_)
    {
        error = "C/C++ functions must be configured before the namespace model is built";
        return false;
    }
    std::unordered_set<std::string> identities;
    for (const auto& function : functions)
    {
        if (function.name.empty() || function.moduleName.empty() || function.declaredTypeKey.empty() ||
            function.mangledName.empty() || function.cppCanonicalIdentity.empty() ||
            function.cppCallingConvention.empty() || function.signatureKey.empty() ||
            function.callableIdentityKey.empty())
        {
            error = "incomplete imported C/C++ function";
            return false;
        }
        for (const auto& parameter : function.parameters)
        {
            if (parameter.typeKey.empty())
            {
                error = "imported C/C++ function has an unmapped parameter";
                return false;
            }
        }
        const std::string identity =
            std::to_string(function.projectOrdinal) + "\x1f" +
            (function.cppTemplateSpecialization ? function.namespaceName + "\x1f" + function.name + "\x1f"
                                                : std::string{}) +
            function.cppCanonicalIdentity;
        if (!identities.insert(identity).second)
        {
            error = "duplicate imported C/C++ function identity";
            return false;
        }
    }
    cppImportedFunctions_ = std::move(functions);
    error.clear();
    return true;
}

bool ProjectNamespaceFunctionModel::setCppImportedStates(std::vector<NamespaceStateSymbol> states, std::string& error)
{
    if (built_)
    {
        error = "C/C++ globals must be configured before the namespace model is built";
        return false;
    }
    std::unordered_set<std::string> identities;
    for (const auto& state : states)
    {
        // T13-022: a C++ constant is an integer, floating or bool value. / Una constante C++ es un valor.
        const bool enumConstant = state.isCppEnumConstant && state.isConst && !state.isCppExternal &&
                                  (state.initializerKind == NamespaceStateInitializerKind::Integer ||
                                   state.initializerKind == NamespaceStateInitializerKind::Floating ||
                                   state.initializerKind == NamespaceStateInitializerKind::Boolean) &&
                                  !state.storageName.empty();
        const bool externalGlobal = !state.isCppEnumConstant && state.isCppExternal && !state.isConst &&
                                    (!state.storageName.empty() || !state.cppImportError.empty());
        if ((!enumConstant && !externalGlobal) || state.isPrecompiled || state.name.empty() ||
            state.moduleName.empty() || state.declaredTypeKey.empty() ||
            (enumConstant && !state.cppImportError.empty()))
        {
            error = "incomplete imported C/C++ global";
            return false;
        }
        if (!identities.insert(nameLookupKey(state.projectOrdinal, state.namespaceName, state.name)).second)
        {
            error = "duplicate imported C/C++ global";
            return false;
        }
    }
    cppImportedStates_ = std::move(states);
    error.clear();
    return true;
}

bool ProjectNamespaceFunctionModel::setCppDeferredFunctions(
    std::vector<interop::CppDeferredFunctionCandidate> functions, std::string& error)
{
    if (built_)
    {
        error = "deferred C/C++ functions must be configured before the namespace model is built";
        return false;
    }
    for (const auto& function : functions)
    {
        if (!function.syntax || function.reason.empty() || function.declarationProjectFile.empty() ||
            !function.declaration || function.declaration->qualifiedName.empty() ||
            function.declaration->canonicalFunctionType.empty())
        {
            error = "incomplete deferred C/C++ function";
            return false;
        }
    }
    // PF2: There is a candidate per call site, and the bodies ask for the candidates of one call; they are kept
    //     grouped by call syntax, in their original order within each call.
    std::stable_sort(functions.begin(), functions.end(),
                     [](const auto& left, const auto& right)
                     {
                         return std::less<const ast::AstNode*>{}(left.syntax, right.syntax);
                     });
    cppDeferredOperatorsByProjectAndName_.clear();
    for (const auto& function : functions)
    {
        if (!function.directCall && function.declaration && function.declaration->name.starts_with("operator"))
        {
            cppDeferredOperatorsByProjectAndName_[{function.consumerProject, function.declaration->name}].push_back(
                function);
        }
    }
    cppDeferredFunctions_ = std::move(functions);
    error.clear();
    return true;
}

std::span<const interop::CppDeferredFunctionCandidate>
ProjectNamespaceFunctionModel::cppDeferredFunctions() const noexcept
{
    return cppDeferredFunctions_;
}

std::span<const interop::CppDeferredFunctionCandidate>
ProjectNamespaceFunctionModel::cppDeferredFunctionsFor(const ast::AstNode* syntax) const noexcept
{
    const auto bySyntax = [](const interop::CppDeferredFunctionCandidate& candidate, const ast::AstNode* node)
    {
        return std::less<const ast::AstNode*>{}(candidate.syntax, node);
    };
    const auto first = std::lower_bound(cppDeferredFunctions_.begin(), cppDeferredFunctions_.end(), syntax, bySyntax);
    auto last = first;
    while (last != cppDeferredFunctions_.end() && last->syntax == syntax)
    {
        ++last;
    }
    return {first, last};
}

std::span<const interop::CppDeferredFunctionCandidate>
ProjectNamespaceFunctionModel::cppDeferredOperatorsFor(std::size_t consumerProject,
                                                       std::string_view operatorName) const noexcept
{
    const auto found = cppDeferredOperatorsByProjectAndName_.find(
        std::pair<std::size_t, std::string>{consumerProject, std::string(operatorName)});
    if (found == cppDeferredOperatorsByProjectAndName_.end())
    {
        return {};
    }
    return found->second;
}

bool ProjectNamespaceFunctionModel::setCaptureCppFunctionDemands(bool enabled) noexcept
{
    if (built_)
    {
        return false;
    }
    captureCppFunctionDemands_ = enabled;
    return true;
}

void ProjectNamespaceFunctionModel::setCppMacroCallWrappers(
    std::unordered_map<const ast::AstNode*, CppMacroCallWrapper> wrappers)
{
    cppMacroCallWrappers_ = std::move(wrappers);
}

const CppMacroCallWrapper* ProjectNamespaceFunctionModel::cppMacroCallWrapper(const ast::AstNode* syntax) const
{
    const auto found = cppMacroCallWrappers_.find(syntax);
    return found == cppMacroCallWrappers_.end() ? nullptr : &found->second;
}

void ProjectNamespaceFunctionModel::setCppTemplateCallSites(
    std::unordered_map<const ast::AstNode*, CppTemplateCallSite> sites)
{
    cppTemplateCallSites_ = std::move(sites);
}

const CppTemplateCallSite* ProjectNamespaceFunctionModel::cppTemplateCallSite(const ast::AstNode* syntax) const
{
    const auto found = cppTemplateCallSites_.find(syntax);
    return found == cppTemplateCallSites_.end() ? nullptr : &found->second;
}

void ProjectNamespaceFunctionModel::recordCppTemplateDeduction(CppTemplateDeductionRequest request) const
{
    std::lock_guard lock(cppTemplateDeductions_->mutex);
    cppTemplateDeductions_->requests.push_back(std::move(request));
}

std::vector<CppTemplateDeductionRequest> ProjectNamespaceFunctionModel::cppTemplateDeductions() const
{
    std::lock_guard lock(cppTemplateDeductions_->mutex);
    return cppTemplateDeductions_->requests;
}

std::span<const CppFunctionDemand> ProjectNamespaceFunctionModel::cppFunctionDemands() const noexcept
{
    return cppFunctionDemands_;
}

void ProjectNamespaceFunctionModel::resetBuildState()
{
    functions_.clear();
    cppFunctionDemands_.clear();
    states_.clear();
    stateByName_.clear();
    functionsByName_.clear();
    functionsByNamespaceName_.clear();
    cppFunctionsByNamespacePrefix_.clear();
    statesByNamespaceName_.clear();
    extensionFunctionsByName_.clear();
    cppExtensionFunctionsByName_.clear();
    extensionFunctionIndexBuilt_ = false;
    referenceBindings_.clear();
    referenceBindingBySyntax_.clear();
    // LKF-393: state references belong to the build that bound them, like function references.
    // LKF-393: las referencias a estado pertenecen al build que las enlazó, como las de funciones.
    stateReferenceBindings_.clear();
    stateReferenceBindingBySyntax_.clear();
    extensionBindings_.clear();
    extensionBindingBySyntax_.clear();
    completionScopes_.clear();
    built_ = false;
}

void ProjectNamespaceFunctionModel::indexImportedFunction(std::size_t ordinal)
{
    const NamespaceFunctionSymbol& function = functions_[ordinal];
    // T10-002: the same ordinal is also indexed under each alternate C++ namespace.
    std::vector<std::string> namespaces{function.namespaceName};
    for (const auto& alternate : function.cppAlternateNamespaces)
    {
        if (std::find(namespaces.begin(), namespaces.end(), alternate) == namespaces.end())
        {
            namespaces.push_back(alternate);
        }
    }
    for (const auto& namespaceName : namespaces)
    {
        functionsByName_[nameLookupKey(function.projectOrdinal, namespaceName, function.name)].push_back(ordinal);
        functionsByNamespaceName_[namespaceName][function.name].push_back(ordinal);
        std::size_t prefixEnd = 0;
        while (prefixEnd < namespaceName.size())
        {
            prefixEnd = namespaceName.find('.', prefixEnd);
            cppFunctionsByNamespacePrefix_[namespaceName.substr(0, prefixEnd)].push_back(ordinal);
            if (prefixEnd == std::string::npos)
            {
                break;
            }
            ++prefixEnd;
        }
    }
}

bool ProjectNamespaceFunctionModel::appendCppImportedFunctions(std::vector<NamespaceFunctionSymbol> functions,
                                                               const ProjectNameLookup& nameLookup, std::string& error)
{
    if (!built_)
    {
        error = "C/C++ functions can be appended only to a built namespace model";
        return false;
    }
    // The checks of setCppImportedFunctions over the old and new imported functions together.
    std::vector<NamespaceFunctionSymbol> combined = cppImportedFunctions_;
    combined.insert(combined.end(), functions.begin(), functions.end());
    built_ = false;
    std::vector<NamespaceFunctionSymbol> previous = std::move(cppImportedFunctions_);
    const bool valid = setCppImportedFunctions(std::move(combined), error);
    built_ = true;
    if (!valid)
    {
        cppImportedFunctions_ = std::move(previous);
        return false;
    }
    const auto modules = nameLookup.modules();
    for (const auto& function : functions)
    {
        // As build(): a function of an invalid project owner is not installed (build also reports it).
        if (function.projectOrdinal >= modules.size() || !modules[function.projectOrdinal] ||
            modules[function.projectOrdinal]->moduleName() != function.moduleName)
        {
            continue;
        }
        const std::size_t ordinal = functions_.size();
        functions_.push_back(function);
        indexImportedFunction(ordinal);
    }
    buildExtensionFunctionIndex();
    error.clear();
    return true;
}

void ProjectNamespaceFunctionModel::buildExtensionFunctionIndex()
{
    extensionFunctionsByName_.clear();
    cppExtensionFunctionsByName_.clear();
    for (std::size_t ordinal = 0; ordinal < functions_.size(); ++ordinal)
    {
        const NamespaceFunctionSymbol& function = functions_[ordinal];
        if (function.isExtension)
        {
            extensionFunctionsByName_[function.name].push_back(ordinal);
            if (function.cppMemberTemplate)
            {
                cppExtensionFunctionsByName_[function.name].push_back(ordinal);
            }
        }
    }
    extensionFunctionIndexBuilt_ = true;
}

void ProjectNamespaceFunctionModel::configureNamespaceFunctionOperator(NamespaceFunctionSymbol& candidate) const
{
    candidate.operatorToken = lexer::TokenKind::Invalid;
    if (!candidate.isExtension)
    {
        return;
    }

    // NS304-T08-F04: recover the operator token from the operator name (operator+ -> +).
    const std::string_view name = candidate.name;
    constexpr std::string_view prefix = "operator";
    if (!name.starts_with(prefix))
    {
        return;
    }

    const std::string_view spelling = name.substr(prefix.size());
    if (spelling == "+")
    {
        candidate.operatorToken = lexer::TokenKind::Plus;
    }
    else if (spelling == "-")
    {
        candidate.operatorToken = lexer::TokenKind::Minus;
    }
    else if (spelling == "*")
    {
        candidate.operatorToken = lexer::TokenKind::Star;
    }
    else if (spelling == "/")
    {
        candidate.operatorToken = lexer::TokenKind::Slash;
    }
    else if (spelling == "%")
    {
        candidate.operatorToken = lexer::TokenKind::Percent;
    }
    else if (spelling == "!")
    {
        candidate.operatorToken = lexer::TokenKind::Bang;
    }
    else if (spelling == "~")
    {
        candidate.operatorToken = lexer::TokenKind::Tilde;
    }
    else if (spelling == "&")
    {
        candidate.operatorToken = lexer::TokenKind::Amp;
    }
    else if (spelling == "|")
    {
        candidate.operatorToken = lexer::TokenKind::Pipe;
    }
    else if (spelling == "^")
    {
        candidate.operatorToken = lexer::TokenKind::Caret;
    }
    else if (spelling == "<<")
    {
        candidate.operatorToken = lexer::TokenKind::LessLess;
    }
    else if (spelling == ">>")
    {
        candidate.operatorToken = lexer::TokenKind::GreaterGreater;
    }
    else if (spelling == "==")
    {
        candidate.operatorToken = lexer::TokenKind::EqualEqual;
    }
    else if (spelling == "!=")
    {
        candidate.operatorToken = lexer::TokenKind::BangEqual;
    }
    else if (spelling == "<=")
    {
        candidate.operatorToken = lexer::TokenKind::LessEqual;
    }
    else if (spelling == ">=")
    {
        candidate.operatorToken = lexer::TokenKind::GreaterEqual;
    }
    else if (spelling == "<")
    {
        candidate.operatorToken = lexer::TokenKind::Less;
    }
    else if (spelling == ">")
    {
        candidate.operatorToken = lexer::TokenKind::Greater;
    }
}

void ProjectNamespaceFunctionModel::initializeNamespaceFunction(NamespaceFunctionSymbol& candidate,
                                                                const NamespaceFunctionDeclaration& declaration,
                                                                const ProjectNameLookup& nameLookup,
                                                                const ProjectMemberModel& memberModel,
                                                                diagnostics::DiagnosticEngine& diagnostics) const
{
    const ast::AstNode& syntax = *declaration.syntax;
    candidate.accessibility = declaration.accessibility;
    candidate.projectOrdinal = declaration.projectOrdinal;
    candidate.sourceOrdinal = declaration.sourceOrdinal;
    candidate.fileId = declaration.fileId;
    candidate.range = declaration.range;
    candidate.sourcePath = declaration.sourcePath;
    candidate.moduleName = declaration.moduleName;
    candidate.namespaceName = declaration.namespaceName;
    candidate.name = declaration.name;
    candidate.declaredTypeSyntax = syntax.typeSyntax();
    candidate.declaredTypeKey = memberModel.canonicalTypeKey(syntax.typeSyntax(), nameLookup);
    candidate.declaredErrorTypeSyntax = syntax.throwsTypeSyntax();
    candidate.declaredErrorTypeKey = syntax.throwsTypeSyntax() == nullptr
                                         ? std::string{}
                                         : memberModel.canonicalTypeKey(syntax.throwsTypeSyntax(), nameLookup);
    if (!candidate.declaredErrorTypeKey.empty())
    {
        candidate.effects = candidate.effects.with(sema::Effect::Throws);
    }
    candidate.declaredOwnership = ownershipKindFromSyntax(syntax.typeSyntax());
    candidate.declarationSyntax = declaration.syntax;
    candidate.definitionSyntax = declaration.hasBody ? declaration.syntax : nullptr;
    candidate.isReferenceReturn = syntax.isReference();
    candidate.returnLifetimeName = syntax.lifetimeName();
    for (const ast::LifetimeParameterSyntax& parameter : syntax.lifetimeParameters())
    {
        candidate.lifetimeParameters.push_back(parameter.name);
    }
    for (const ast::LifetimeOutlivesConstraint& constraint : syntax.lifetimeOutlivesConstraints())
    {
        candidate.lifetimeOutlivesConstraints.emplace_back(constraint.longer, constraint.shorter);
    }
    candidate.isVariadic = syntax.isVariadic();
    candidate.inliningPolicy = syntax.hasModifier(lexer::TokenKind::KwForceInline) ? InliningPolicy::Required
                               : syntax.hasModifier(lexer::TokenKind::KwNoInline)  ? InliningPolicy::Forbidden
                               : syntax.hasModifier(lexer::TokenKind::KwInline)    ? InliningPolicy::Preferred
                                                                                   : InliningPolicy::Automatic;
    candidate.isExternC = syntax.flag() || syntax.hasModifier(lexer::TokenKind::KwExtern);
    if (candidate.isExternC && !candidate.declaredErrorTypeKey.empty())
    {
        diagnostics.report(
            diagnostics::DiagnosticId::InvalidExternCSignature, diagnostics::DiagnosticSeverity::Error, candidate.range,
            "extern C namespace function '" + candidate.name +
                "' cannot declare throws; catch and translate the error in an explicit non-throwing adapter");
    }
    candidate.isExportedC = syntax.hasModifier(lexer::TokenKind::KwExport);
    candidate.isPrecompiled = declaration.isPrecompiled;
    candidate.isExtension = isExtensionDeclaration(syntax);
    candidate.isStaticExtension = isStaticExtensionDeclaration(syntax);
    configureNamespaceFunctionOperator(candidate);
    candidate.parts.push_back(NamespaceFunctionPart{declaration.accessibility, declaration.sourceOrdinal,
                                                    declaration.fileId, declaration.range, declaration.sourcePath,
                                                    declaration.syntax, declaration.hasBody});
}

MethodParameterSymbol ProjectNamespaceFunctionModel::initializeNamespaceFunctionParameter(
    const ast::AstNode& parameterNode, const NamespaceFunctionDeclaration& declaration,
    const ProjectNameLookup& nameLookup, const ProjectMemberModel& memberModel) const
{
    MethodParameterSymbol parameter;
    parameter.name = parameterNode.text();
    parameter.passKind = parameterPassKind(parameterNode);
    parameter.typeSyntax = parameterNode.typeSyntax();
    parameter.typeKey = memberModel.canonicalTypeKey(parameter.typeSyntax, nameLookup);
    parameter.pointerPointeeReadonly = parameter.typeSyntax != nullptr && parameter.typeSyntax->isPointeeConst();
    parameter.pointerPointeeVolatile = parameter.typeSyntax != nullptr && parameter.typeSyntax->isPointeeVolatile();
    parameter.pointerLevelQualifiers =
        parameter.typeSyntax != nullptr ? parameter.typeSyntax->pointerLevelQualifiers() : 0U;
    parameter.ownership = ownershipKindFromSyntax(parameter.typeSyntax);
    parameter.fileId = declaration.fileId;
    parameter.range = parameterNode.range();
    parameter.syntax = &parameterNode;
    // L-021: a named constant default is its literal. / Un predeterminado con nombre es su literal.
    parameter.defaultValueSyntax = ProjectMemberModel::resolveNamedDefaultValue(parameterNode.first());
    parameter.isParameterPack = parameterNode.auxiliaryText() == "params";
    if (parameter.passKind != ParameterPassKind::Value)
    {
        parameter.pointeeTypeKey = parameter.typeKey.empty() || parameter.typeKey.back() != '*'
                                       ? parameter.typeKey
                                       : parameter.typeKey.substr(0, parameter.typeKey.size() - 1);
    }
    return parameter;
}

void ProjectNamespaceFunctionModel::validateNamespaceFunctionParameterPack(
    MethodParameterSymbol& parameter, bool& sawParameterPack, const ProjectNameLookup& nameLookup,
    const ProjectMemberModel& memberModel, diagnostics::DiagnosticEngine& diagnostics,
    const ProjectGenericModel* genericModel) const
{
    if (sawParameterPack)
    {
        diagnostics.report(diagnostics::DiagnosticId::InvalidType, diagnostics::DiagnosticSeverity::Error,
                           parameter.range, "a typed parameter pack must be the final parameter");
    }
    if (!parameter.isParameterPack)
    {
        return;
    }

    sawParameterPack = true;
    const bool validPackSyntax = parameter.typeSyntax != nullptr &&
                                 (parameter.typeSyntax->baseName() == "ReadOnlySpan" ||
                                  parameter.typeSyntax->baseName().ends_with(".ReadOnlySpan")) &&
                                 parameter.typeSyntax->typeArguments().size() == 1U;
    if (validPackSyntax)
    {
        parameter.parameterPackElementTypeKey =
            memberModel.canonicalTypeKey(parameter.typeSyntax->typeArguments().front(), nameLookup);
    }
    else if (genericModel != nullptr)
    {
        const GenericSpecializationRecord* specialization = genericModel->specializationForTypeKey(parameter.typeKey);
        if (specialization != nullptr && specialization->templateKey.find("ReadOnlySpan`1") != std::string::npos &&
            specialization->typeArguments.size() == 1U)
        {
            parameter.parameterPackElementTypeKey =
                ProjectMemberModel::canonicalGenericArgumentKey(specialization->typeArguments.front(), nameLookup);
        }
    }
    if (parameter.parameterPackElementTypeKey.empty())
    {
        diagnostics.report(diagnostics::DiagnosticId::InvalidType, diagnostics::DiagnosticSeverity::Error,
                           parameter.range,
                           "params requires ReadOnlySpan<T>; implicit heap arrays are forbidden (resolved '" +
                               parameter.typeKey + "')");
    }
    if (parameter.defaultValueSyntax != nullptr)
    {
        diagnostics.report(diagnostics::DiagnosticId::InvalidOperand, diagnostics::DiagnosticSeverity::Error,
                           parameter.range, "a typed parameter pack cannot declare a default value");
    }
}

void ProjectNamespaceFunctionModel::bindNamespaceFunctionParameterLifetime(
    MethodParameterSymbol& parameter, const ast::AstNode& syntax, std::size_t parameterIndex,
    diagnostics::DiagnosticEngine& diagnostics) const
{
    if (!parameter.syntax->lifetimeName().empty())
    {
        parameter.lifetimeName = parameter.syntax->lifetimeName();
        if (parameter.passKind == ParameterPassKind::Out)
        {
            diagnostics.report(
                diagnostics::DiagnosticId::InvalidType, diagnostics::DiagnosticSeverity::Error, parameter.range,
                "out parameter '" + parameter.name + "' initializes storage and cannot carry an input lifetime");
        }
        else if (parameter.passKind == ParameterPassKind::Value)
        {
            diagnostics.report(diagnostics::DiagnosticId::InvalidType, diagnostics::DiagnosticSeverity::Error,
                               parameter.range, "only ref or in parameters may carry a named lifetime");
        }
        else if (!declaresLifetime(syntax, parameter.lifetimeName))
        {
            diagnostics.report(
                diagnostics::DiagnosticId::UnknownIdentifier, diagnostics::DiagnosticSeverity::Error, parameter.range,
                "parameter '" + parameter.name + "' names undeclared lifetime '" + parameter.lifetimeName + "'");
        }
    }
    else if (parameter.passKind == ParameterPassKind::Ref || parameter.passKind == ParameterPassKind::In)
    {
        parameter.lifetimeName = "$p" + std::to_string(parameterIndex);
    }
}

void ProjectNamespaceFunctionModel::recordNamespaceFunctionParameter(
    NamespaceFunctionSymbol& candidate, MethodParameterSymbol parameter,
    const NamespaceFunctionDeclaration& declaration,
    std::unordered_map<std::string, const ast::AstNode*>& parameterNames,
    diagnostics::DiagnosticEngine& diagnostics) const
{
    const auto [previous, inserted] = parameterNames.emplace(parameter.name, parameter.syntax);
    if (!inserted)
    {
        diagnostics.report(
            diagnostics::DiagnosticId::DuplicateSymbol, diagnostics::DiagnosticSeverity::Error, parameter.range,
            "duplicate parameter '" + parameter.name + "' in namespace function '" + declaration.name + "'");
        diagnostics.report(diagnostics::DiagnosticId::PreviousDeclaration, diagnostics::DiagnosticSeverity::Note,
                           previous->second->range(), "previous parameter declaration is here");
    }
    candidate.parameters.push_back(std::move(parameter));
}

void ProjectNamespaceFunctionModel::collectNamespaceFunctionParameters(
    NamespaceFunctionSymbol& candidate, const NamespaceFunctionDeclaration& declaration, const ast::AstNode& syntax,
    const ProjectNameLookup& nameLookup, const ProjectMemberModel& memberModel,
    diagnostics::DiagnosticEngine& diagnostics, const ProjectGenericModel* genericModel) const
{
    std::unordered_map<std::string, const ast::AstNode*> parameterNames;
    bool sawParameterPack = false;
    for (const ast::AstNode* parameterNode : syntax.children())
    {
        if (parameterNode == nullptr || parameterNode->kind() != ast::AstNodeKind::ParameterDeclaration)
        {
            continue;
        }
        MethodParameterSymbol parameter =
            initializeNamespaceFunctionParameter(*parameterNode, declaration, nameLookup, memberModel);
        validateNamespaceFunctionParameterPack(parameter, sawParameterPack, nameLookup, memberModel, diagnostics,
                                               genericModel);
        bindNamespaceFunctionParameterLifetime(parameter, syntax, candidate.parameters.size(), diagnostics);
        recordNamespaceFunctionParameter(candidate, std::move(parameter), declaration, parameterNames, diagnostics);
    }
}

void ProjectNamespaceFunctionModel::validateNamespaceFunctionReturnLifetimeSource(
    const NamespaceFunctionSymbol& candidate, diagnostics::DiagnosticEngine& diagnostics) const
{
    if (candidate.returnLifetimeName == "static" || candidate.returnLifetimeName == "this" ||
        candidate.returnLifetimeName.empty())
    {
        return;
    }
    const bool hasSource = std::ranges::any_of(
        candidate.parameters,
        [&](const MethodParameterSymbol& parameter)
        {
            return (parameter.passKind == ParameterPassKind::Ref || parameter.passKind == ParameterPassKind::In) &&
                   lifetimeOutlives(candidate.lifetimeOutlivesConstraints, parameter.lifetimeName,
                                    candidate.returnLifetimeName);
        });
    if (!hasSource)
    {
        diagnostics.report(diagnostics::DiagnosticId::InvalidReturn, diagnostics::DiagnosticSeverity::Error,
                           candidate.range,
                           "ref return lifetime '" + candidate.returnLifetimeName +
                               "' has no ref/in parameter whose lifetime outlives it");
    }
}

void ProjectNamespaceFunctionModel::validateNamespaceFunctionLifetimes(NamespaceFunctionSymbol& candidate,
                                                                       const ast::AstNode& syntax,
                                                                       diagnostics::DiagnosticEngine& diagnostics) const
{
    if (candidate.isReferenceReturn)
    {
        if (candidate.returnLifetimeName.empty())
        {
            std::unordered_set<std::string> inputs;
            for (const MethodParameterSymbol& parameter : candidate.parameters)
            {
                if (parameter.passKind == ParameterPassKind::Ref || parameter.passKind == ParameterPassKind::In)
                {
                    inputs.insert(parameter.lifetimeName);
                }
            }
            if (inputs.size() == 1U)
            {
                candidate.returnLifetimeName = *inputs.begin();
            }
            else if (inputs.empty())
            {
                candidate.returnLifetimeName = "static";
            }
            else
            {
                diagnostics.report(diagnostics::DiagnosticId::InvalidReturn, diagnostics::DiagnosticSeverity::Error,
                                   candidate.range,
                                   "ref-returning function '" + candidate.name +
                                       "' has multiple input lifetimes; write ref[a] and bind the "
                                       "intended ref/in parameters to lifetime a");
            }
        }
        else if (candidate.returnLifetimeName == "this")
        {
            diagnostics.report(diagnostics::DiagnosticId::InvalidReturn, diagnostics::DiagnosticSeverity::Error,
                               candidate.range, "lifetime 'this' is unavailable on a namespace function");
        }
        else if (candidate.returnLifetimeName != "static" && !declaresLifetime(syntax, candidate.returnLifetimeName))
        {
            diagnostics.report(diagnostics::DiagnosticId::UnknownIdentifier, diagnostics::DiagnosticSeverity::Error,
                               candidate.range,
                               "ref return of '" + candidate.name + "' names undeclared lifetime '" +
                                   candidate.returnLifetimeName + "'");
        }
        validateNamespaceFunctionReturnLifetimeSource(candidate, diagnostics);
        if (const auto cycle = lifetimeCycle(candidate.lifetimeOutlivesConstraints))
        {
            diagnostics.report(
                diagnostics::DiagnosticId::InvalidType, diagnostics::DiagnosticSeverity::Error, candidate.range,
                "lifetime constraints contain a cycle between '" + cycle->first + "' and '" + cycle->second + "'");
        }
    }
    else if (const auto cycle = lifetimeCycle(candidate.lifetimeOutlivesConstraints))
    {
        diagnostics.report(
            diagnostics::DiagnosticId::InvalidType, diagnostics::DiagnosticSeverity::Error, candidate.range,
            "lifetime constraints contain a cycle between '" + cycle->first + "' and '" + cycle->second + "'");
    }
}

void ProjectNamespaceFunctionModel::finalizeNamespaceFunctionIdentity(NamespaceFunctionSymbol& candidate,
                                                                      diagnostics::DiagnosticEngine& diagnostics) const
{
    candidate.signatureKey = candidate.name + '(';
    for (std::size_t index = 0; index < candidate.parameters.size(); ++index)
    {
        if (index != 0)
        {
            candidate.signatureKey.push_back(',');
        }
        const MethodParameterSymbol& parameter = candidate.parameters[index];
        candidate.signatureKey += ownershipSignaturePrefix(parameter.ownership);
        if (parameter.passKind != ParameterPassKind::Value)
        {
            candidate.signatureKey += parameterPassKindKeyword(parameter.passKind);
            candidate.signatureKey.push_back(' ');
        }
        candidate.signatureKey += parameter.typeKey;
    }
    candidate.signatureKey.push_back(')');
    candidate.callableIdentityKey = "function:" + candidate.moduleName + "::" + candidate.namespaceName + "." +
                                    candidate.signatureKey + (candidate.isExternC ? "|extern-c" : "|native") +
                                    (candidate.isVariadic ? "|variadic" : "");
    candidate.mangledName = namespaceFunctionMangledName(candidate);
    if (candidate.isExportedC && candidate.accessibility != NamespaceFunctionAccessibility::Public)
    {
        diagnostics.report(diagnostics::DiagnosticId::InvalidExternCSignature, diagnostics::DiagnosticSeverity::Error,
                           candidate.range, "exported namespace function '" + candidate.name + "' must be public");
    }
}

void ProjectNamespaceFunctionModel::mergeNamespaceFunction(
    NamespaceFunctionSymbol candidate, const NamespaceFunctionDeclaration& declaration,
    diagnostics::DiagnosticEngine& diagnostics, std::unordered_map<std::string, std::size_t>& symbolByIdentity,
    std::unordered_map<std::string, std::size_t>& exportedCByName)
{
    const std::string identity = mergeKey(candidate);
    const auto existing = symbolByIdentity.find(identity);
    if (existing == symbolByIdentity.end())
    {
        const std::size_t ordinal = functions_.size();
        if (candidate.isExportedC)
        {
            const auto [previousExport, insertedExport] = exportedCByName.emplace(candidate.name, ordinal);
            if (!insertedExport)
            {
                diagnostics.report(
                    diagnostics::DiagnosticId::DuplicateSymbol, diagnostics::DiagnosticSeverity::Error, candidate.range,
                    "C ABI symbol '" + candidate.name + "' is exported by more than one namespace function");
                reportPrevious(functions_[previousExport->second], diagnostics);
            }
        }
        symbolByIdentity.emplace(identity, ordinal);
        functionsByName_[nameLookupKey(candidate.projectOrdinal, candidate.namespaceName, candidate.name)].push_back(
            ordinal);
        functionsByNamespaceName_[candidate.namespaceName][candidate.name].push_back(ordinal);
        functions_.push_back(std::move(candidate));
        return;
    }

    NamespaceFunctionSymbol& symbol = functions_[existing->second];
    const bool compatible = compatibleDeclarations(symbol, declaration, candidate.declaredTypeKey,
                                                   candidate.declaredOwnership, candidate.declaredErrorTypeKey);
    if (!compatible)
    {
        diagnostics.report(diagnostics::DiagnosticId::ConflictingFunctionDeclaration,
                           diagnostics::DiagnosticSeverity::Error, declaration.range,
                           "declaration of namespace function '" + candidate.signatureKey +
                               "' conflicts with its previous declaration");
        reportPrevious(symbol, diagnostics);
        return;
    }
    if (declaration.hasBody && symbol.definitionSyntax != nullptr)
    {
        diagnostics.report(diagnostics::DiagnosticId::DuplicateFunctionDefinition,
                           diagnostics::DiagnosticSeverity::Error, declaration.range,
                           "namespace function '" + candidate.signatureKey + "' already has a definition");
        reportPrevious(symbol, diagnostics);
        return;
    }
    symbol.parts.push_back(candidate.parts.front());
    if (declaration.hasBody)
    {
        symbol.definitionSyntax = declaration.syntax;
        symbol.inliningPolicy = candidate.inliningPolicy;
        // EN: LKF-392: the body binds the names, lifetimes and constraints its own declaration writes.
        //     The prototype's parameters were kept, so `int F(int x);` followed by
        //     `int F(int y) { return y; }` failed with "unknown identifier 'y'". The signature key is
        //     equal by construction, so the types and pass modes agree.
        // ES: LKF-392: el cuerpo enlaza los nombres, lifetimes y restricciones que escribe su propia
        //     declaración. Se conservaban los parámetros del prototipo, así que `int F(int x);` seguido
        //     de `int F(int y) { return y; }` fallaba con "unknown identifier 'y'". La clave de firma es
        //     igual por construcción, así que tipos y modos de paso coinciden.
        symbol.parameters = candidate.parameters;
        symbol.lifetimeParameters = candidate.lifetimeParameters;
        symbol.lifetimeOutlivesConstraints = candidate.lifetimeOutlivesConstraints;
    }
}

void ProjectNamespaceFunctionModel::collectNamespaceFunction(
    const NamespaceFunctionDeclaration& declaration, const ProjectNameLookup& nameLookup,
    const ProjectMemberModel& memberModel, diagnostics::DiagnosticEngine& diagnostics,
    const ProjectGenericModel* genericModel, std::unordered_map<std::string, std::size_t>& symbolByIdentity,
    std::unordered_map<std::string, std::size_t>& exportedCByName)
{
    if (declaration.syntax == nullptr)
    {
        return;
    }
    const ast::AstNode& syntax = *declaration.syntax;
    NamespaceFunctionSymbol candidate;
    // EN: A declaration of a restored API unit with a snapshot entry is installed (plan 3.4).
    // ES: Una declaración de una unidad de API restaurada con entrada en el snapshot se instala (plan 3.4).
    if (!installSnapshotFunction(declaration, candidate))
    {
        initializeNamespaceFunction(candidate, declaration, nameLookup, memberModel, diagnostics);
        collectNamespaceFunctionParameters(candidate, declaration, syntax, nameLookup, memberModel, diagnostics,
                                           genericModel);
        validateNamespaceFunctionLifetimes(candidate, syntax, diagnostics);
        finalizeNamespaceFunctionIdentity(candidate, diagnostics);
        captureSnapshotFunction(declaration, candidate);
    }
    mergeNamespaceFunction(std::move(candidate), declaration, diagnostics, symbolByIdentity, exportedCByName);
}

void ProjectNamespaceFunctionModel::collectNamespaceFunctions(
    const ProjectNameLookup& nameLookup, const ProjectMemberModel& memberModel,
    diagnostics::DiagnosticEngine& diagnostics, const ProjectGenericModel* genericModel,
    std::unordered_map<std::string, std::size_t>& symbolByIdentity,
    std::unordered_map<std::string, std::size_t>& exportedCByName)
{
    for (const NamespaceFunctionDeclaration& declaration : nameLookup.namespaceFunctions())
    {
        collectNamespaceFunction(declaration, nameLookup, memberModel, diagnostics, genericModel, symbolByIdentity,
                                 exportedCByName);
    }
}

void ProjectNamespaceFunctionModel::collectNamespaceState(const NamespaceStateDeclaration& declaration,
                                                          const ProjectNameLookup& nameLookup,
                                                          const ProjectMemberModel& memberModel,
                                                          diagnostics::DiagnosticEngine& diagnostics)
{
    if (declaration.syntax == nullptr)
    {
        return;
    }
    NamespaceStateSymbol state;
    // EN: A declaration of a restored API unit with a snapshot entry is installed (plan 3.4); its
    //     constant initializer was evaluated by the producer.
    // ES: Una declaración de una unidad de API restaurada con entrada en el snapshot se instala
    //     (plan 3.4); su inicializador constante lo evaluó el productor.
    const bool installed = installSnapshotState(declaration, state);
    if (!installed)
    {
        initializeNamespaceState(state, declaration, nameLookup, memberModel);
    }

    if (memberModel.typeContainsThreadLocalSharedPointer(state.declaredTypeKey))
    {
        diagnostics.report(diagnostics::DiagnosticId::InvalidType, diagnostics::DiagnosticSeverity::Error, state.range,
                           "shared static storage cannot contain a thread-local shared pointer (Rc or WeakRc)");
    }

    const std::string lookupKey = nameLookupKey(state.projectOrdinal, state.namespaceName, state.name);
    const auto previous = stateByName_.find(lookupKey);
    if (previous != stateByName_.end())
    {
        diagnostics.report(diagnostics::DiagnosticId::DuplicateSymbol, diagnostics::DiagnosticSeverity::Error,
                           state.range, "duplicate namespace state '" + state.namespaceName + "." + state.name + "'");
        diagnostics.report(diagnostics::DiagnosticId::PreviousDeclaration, diagnostics::DiagnosticSeverity::Note,
                           states_[previous->second].range, "previous namespace state declaration is here");
        return;
    }
    if (!installed && !initializeNamespaceStateConstant(state))
    {
        // L-023: a non-constant initializer of a mutable state runs at the start of Main (see
        //     injectDynamicNamespaceInitializers). / Un inicializador no constante se ejecuta al inicio de Main.
        // L-058: an initializer that names other constants is retried once every state is collected
        //     (resolvePendingNamespaceConstants). / Se reintenta cuando todos los estados estan recolectados.
        if (!state.isPrecompiled && state.initializerSyntax != nullptr)
        {
            pendingConstantStates_.emplace_back(states_.size(), &declaration);
            stateByName_.emplace(lookupKey, states_.size());
            statesByNamespaceName_[state.namespaceName][state.name].push_back(states_.size());
            states_.push_back(std::move(state));
            return;
        }
        diagnostics.report(state.isConst ? diagnostics::DiagnosticId::ConstRequiresConstant
                                         : diagnostics::DiagnosticId::GlobalRequiresConstant,
                           diagnostics::DiagnosticSeverity::Error,
                           state.initializerSyntax != nullptr ? state.initializerSyntax->range() : state.range,
                           "namespace state '" + state.namespaceName + "." + state.name +
                               "' requires a constant initializer; dynamic initialization is not supported");
    }
    if (!installed)
    {
        captureSnapshotState(declaration, state);
    }
    stateByName_.emplace(lookupKey, states_.size());
    statesByNamespaceName_[state.namespaceName][state.name].push_back(states_.size());
    states_.push_back(std::move(state));
}

void ProjectNamespaceFunctionModel::initializeNamespaceState(NamespaceStateSymbol& state,
                                                             const NamespaceStateDeclaration& declaration,
                                                             const ProjectNameLookup& nameLookup,
                                                             const ProjectMemberModel& memberModel) const
{
    const ast::AstNode& syntax = *declaration.syntax;
    state.accessibility = declaration.accessibility;
    state.projectOrdinal = declaration.projectOrdinal;
    state.sourceOrdinal = declaration.sourceOrdinal;
    state.fileId = declaration.fileId;
    state.range = declaration.range;
    state.sourcePath = declaration.sourcePath;
    state.moduleName = declaration.moduleName;
    state.namespaceName = declaration.namespaceName;
    state.name = declaration.name;
    state.declaredTypeSyntax = syntax.typeSyntax();
    state.declaredTypeKey = memberModel.canonicalTypeKey(syntax.typeSyntax(), nameLookup);
    state.identityKey = "state:" + state.moduleName + "::" + state.namespaceName + "." + state.name;
    state.declarationSyntax = declaration.syntax;
    state.initializerSyntax = syntax.first();
    state.isConst = declaration.isConst;
    state.isPrecompiled = declaration.isPrecompiled;
    state.storageName = namespaceStateStorageName(state);
}

void ProjectNamespaceFunctionModel::collectNamespaceStates(const ProjectNameLookup& nameLookup,
                                                           const ProjectMemberModel& memberModel,
                                                           std::span<const std::unique_ptr<ProjectSyntaxUnit>> units,
                                                           diagnostics::DiagnosticEngine& diagnostics)
{
    dynamicStateOrdinals_.clear();
    pendingConstantStates_.clear();
    for (const NamespaceStateDeclaration& declaration : nameLookup.namespaceStates())
    {
        collectNamespaceState(declaration, nameLookup, memberModel, diagnostics);
    }
    resolvePendingNamespaceConstants(nameLookup, memberModel, diagnostics);
    injectDynamicNamespaceInitializers(nameLookup, units, diagnostics);
}

// EN: L-058. A namespace constant whose initializer names other constants or enumerators (`const int LAST =
//     BUTTON_8;`) is evaluated once every state is collected, repeating until no state resolves, so the declaration
//     order does not matter. What still does not resolve keeps its rule: a mutable state is initialized at the start
//     of Main (L-023), a `const` one is rejected. Complexity: O(pending^2 * states).
// ES: L-058. Una constante de namespace cuyo inicializador nombra otras constantes o enumeradores se evalua cuando
//     todos los estados estan recolectados, repitiendo hasta que ninguno se resuelva, asi el orden no importa. Lo que
//     no se resuelve conserva su regla: un estado mutable se inicializa al inicio de Main, uno `const` se rechaza.
void ProjectNamespaceFunctionModel::resolvePendingNamespaceConstants(const ProjectNameLookup& nameLookup,
                                                                     const ProjectMemberModel& memberModel,
                                                                     diagnostics::DiagnosticEngine& diagnostics)
{
    bool progress = true;
    while (progress && !pendingConstantStates_.empty())
    {
        progress = false;
        for (auto pending = pendingConstantStates_.begin(); pending != pendingConstantStates_.end();)
        {
            NamespaceStateSymbol& state = states_[pending->first];
            const NamespaceStateConstantResolver resolver(states_, state.namespaceName, nameLookup, memberModel);
            if (initializeNamespaceStateConstant(state, &resolver))
            {
                captureSnapshotState(*pending->second, state);
                pending = pendingConstantStates_.erase(pending);
                progress = true;
            }
            else
            {
                ++pending;
            }
        }
    }
    for (const auto& [ordinal, declaration] : pendingConstantStates_)
    {
        NamespaceStateSymbol& state = states_[ordinal];
        if (!state.isConst)
        {
            dynamicStateOrdinals_.push_back(ordinal);
            captureSnapshotState(*declaration, state);
            continue;
        }
        diagnostics.report(diagnostics::DiagnosticId::ConstRequiresConstant, diagnostics::DiagnosticSeverity::Error,
                           state.initializerSyntax != nullptr ? state.initializerSyntax->range() : state.range,
                           "namespace state '" + state.namespaceName + "." + state.name +
                               "' requires a constant initializer; dynamic initialization is not supported");
        captureSnapshotState(*declaration, state);
    }
    pendingConstantStates_.clear();
}

// EN: L-023. C++ runs the dynamic initializers of namespace-scope variables before `main`, in declaration order
//     (`Camera camera(glm::vec3(0.0f, 0.0f, 3.0f));`, `float lastX = SCR_WIDTH / 2.0f;`). A mutable namespace
//     state whose initializer is not a constant is declared zero-initialized and its initializer becomes an
//     assignment inserted at the start of the program's namespace-level `Main`, in declaration order (sources in
//     project order), so it is analyzed and lowered as ordinary code. Without exactly one such `Main` in the
//     state's project (a library), the initializer is still rejected.
// ES: L-023. C++ ejecuta los inicializadores dinamicos de las variables de namespace antes de `main`, en orden de
//     declaracion. Un estado mutable con inicializador no constante se declara en cero y su inicializador se
//     vuelve una asignacion insertada al inicio del `Main` de namespace del programa, en orden de declaracion. Sin
//     exactamente un `Main` asi en el proyecto del estado (una biblioteca), el inicializador se sigue rechazando.
void ProjectNamespaceFunctionModel::injectDynamicNamespaceInitializers(
    const ProjectNameLookup& nameLookup, std::span<const std::unique_ptr<ProjectSyntaxUnit>> units,
    diagnostics::DiagnosticEngine& diagnostics)
{
    if (dynamicStateOrdinals_.empty())
    {
        return;
    }
    const NamespaceFunctionDeclaration* entry = nullptr;
    std::size_t entries = 0;
    for (const NamespaceFunctionDeclaration& function : nameLookup.namespaceFunctions())
    {
        if (function.name == "Main" && function.syntax != nullptr && function.syntax->first() != nullptr &&
            function.syntax->first()->kind() == ast::AstNodeKind::BlockStatement)
        {
            entry = &function;
            ++entries;
        }
    }
    ProjectSyntaxUnit* entryUnit = nullptr;
    if (entries == 1)
    {
        for (const auto& unit : units)
        {
            if (unit && unit->fileId() == entry->fileId && unit->projectOrdinal() == entry->projectOrdinal &&
                unit->sourceOrdinal() == entry->sourceOrdinal)
            {
                entryUnit = unit.get();
                break;
            }
        }
    }
    // Declaration order: by source, then by position (the lookup lists states by name). / Orden de declaracion.
    std::stable_sort(dynamicStateOrdinals_.begin(), dynamicStateOrdinals_.end(),
                     [&](std::size_t a, std::size_t b)
                     {
                         return std::pair(states_[a].sourceOrdinal, states_[a].range.begin().offset()) <
                                std::pair(states_[b].sourceOrdinal, states_[b].range.begin().offset());
                     });
    std::size_t insertAt = 0;
    for (const std::size_t ordinal : dynamicStateOrdinals_)
    {
        NamespaceStateSymbol& state = states_[ordinal];
        if (entries != 1 || entry->projectOrdinal != state.projectOrdinal)
        {
            diagnostics.report(
                diagnostics::DiagnosticId::GlobalRequiresConstant, diagnostics::DiagnosticSeverity::Error,
                state.initializerSyntax->range(),
                "namespace state '" + state.namespaceName + "." + state.name +
                    "' requires a constant initializer; a dynamic initializer runs at the start of Main and needs "
                    "exactly one namespace-level Main in the same project");
            continue;
        }
        if (entryUnit == nullptr)
        {
            diagnostics.report(diagnostics::DiagnosticId::GlobalRequiresConstant,
                               diagnostics::DiagnosticSeverity::Error, state.initializerSyntax->range(),
                               "cannot initialize namespace state '" + state.namespaceName + "." + state.name +
                                   "': the syntax unit for Main is unavailable");
            continue;
        }
        ast::AstNode* initializer = const_cast<ast::AstNode*>(state.initializerSyntax);
        const SourceRange range = initializer->range();
        const auto make = [&](ast::AstNodeKind kind)
        {
            return entryUnit->arena().make<ast::AstNode>(kind, range);
        };
        ast::AstNode* target = nullptr;
        if (entry->namespaceName == state.namespaceName)
        {
            target = make(ast::AstNodeKind::IdentifierExpression);
            target->setText(state.name);
        }
        else
        {
            for (const std::string& segment : splitName(state.namespaceName + "." + state.name))
            {
                if (target == nullptr)
                {
                    target = make(ast::AstNodeKind::IdentifierExpression);
                    target->setText(segment);
                    continue;
                }
                ast::AstNode* member = make(ast::AstNodeKind::MemberExpression);
                member->setFirst(target);
                member->setText(segment);
                target = member;
            }
        }
        ast::AstNode* assignment = make(ast::AstNodeKind::AssignmentExpression);
        assignment->setTokenKind(lexer::TokenKind::Equal);
        // T18: the state's storage holds no object yet; the body analysis treats this store as its initialization.
        assignment->setAuxiliaryText("namespace-state-initializer");
        assignment->setFirst(target);
        assignment->setSecond(initializer);
        ast::AstNode* statement = make(ast::AstNodeKind::ExpressionStatement);
        statement->setFirst(assignment);
        const_cast<ast::AstNode*>(entry->syntax->first())->insertChild(insertAt++, statement);
        // The declaration no longer owns the initializer: the state starts zeroed. / El estado empieza en cero.
        if (state.declarationSyntax != nullptr)
        {
            const_cast<ast::AstNode*>(state.declarationSyntax)->setFirst(nullptr);
        }
        state.initializerSyntax = nullptr;
    }
    dynamicStateOrdinals_.clear();
}

std::span<const std::size_t> ProjectNamespaceFunctionModel::visibleProjects(const ProjectNameLookup& nameLookup,
                                                                            std::size_t projectOrdinal) const
{
    if (projectOrdinal >= nameLookup.modules().size())
    {
        return {};
    }
    return nameLookup.modules()[projectOrdinal]->visibleProjectOrdinals();
}

bool ProjectNamespaceFunctionModel::namespaceExists(const ProjectNameLookup& nameLookup, std::size_t projectOrdinal,
                                                    std::string_view namespaceName) const
{
    const std::vector<std::string> segments = splitName(namespaceName);
    if (projectOrdinal < nameLookup.modules().size() &&
        nameLookup.modules()[projectOrdinal]->globalNamespace().findNamespace(segments) != nullptr)
    {
        return true;
    }
    for (const std::size_t visibleProject : visibleProjects(nameLookup, projectOrdinal))
    {
        if (visibleProject < nameLookup.modules().size() &&
            nameLookup.modules()[visibleProject]->globalNamespace().findNamespace(segments) != nullptr)
        {
            return true;
        }
    }
    const auto imported = cppFunctionsByNamespacePrefix_.find(std::string(namespaceName));
    if (imported != cppFunctionsByNamespacePrefix_.end())
    {
        const auto visible = visibleProjects(nameLookup, projectOrdinal);
        for (const auto ordinal : imported->second)
        {
            const auto& function = functions_[ordinal];
            if (symbolVisibleFrom(function.projectOrdinal, function.accessibility, projectOrdinal, visible))
            {
                return true;
            }
        }
    }
    return false;
}

std::optional<std::string> ProjectNamespaceFunctionModel::resolveNamespace(const ProjectNameLookup& nameLookup,
                                                                           std::size_t projectOrdinal,
                                                                           std::string_view lexicalNamespace,
                                                                           const FunctionLookupEnvironment& environment,
                                                                           std::string written) const
{
    const std::size_t firstDot = written.find('.');
    const std::string first = written.substr(0, firstDot);
    const auto alias = environment.aliases.find(first);
    if (alias != environment.aliases.end())
    {
        written = alias->second + (firstDot == std::string::npos ? std::string{} : written.substr(firstDot));
        return namespaceExists(nameLookup, projectOrdinal, written) ? std::optional<std::string>(std::move(written))
                                                                    : std::nullopt;
    }
    std::vector<std::string> lexicalSegments = splitName(lexicalNamespace);
    while (true)
    {
        const std::string prefix = joinName(lexicalSegments);
        const std::string candidate = prefix.empty() ? written : prefix + "." + written;
        if (namespaceExists(nameLookup, projectOrdinal, candidate))
        {
            return candidate;
        }
        if (lexicalSegments.empty())
        {
            break;
        }
        lexicalSegments.pop_back();
    }
    return std::nullopt;
}

std::span<const std::size_t> ProjectNamespaceFunctionModel::ordinalsInNamespace(const OrdinalsByNamespaceName& index,
                                                                                std::string_view namespaceName,
                                                                                std::string_view name) noexcept
{
    const auto byName = index.find(namespaceName);
    if (byName == index.end())
    {
        return {};
    }
    const auto ordinals = byName->second.find(name);
    if (ordinals == byName->second.end())
    {
        return {};
    }
    return ordinals->second;
}

bool ProjectNamespaceFunctionModel::symbolVisibleFrom(std::size_t symbolProject,
                                                      NamespaceFunctionAccessibility accessibility,
                                                      std::size_t projectOrdinal,
                                                      std::span<const std::size_t> visible) noexcept
{
    // EN: Own project: always. Another project: public and listed among the visible projects.
    // ES: Proyecto propio: siempre. Otro proyecto: público y listado entre los proyectos visibles.
    if (symbolProject == projectOrdinal)
    {
        return true;
    }
    return accessibility == NamespaceFunctionAccessibility::Public &&
           std::find(visible.begin(), visible.end(), symbolProject) != visible.end();
}

void ProjectNamespaceFunctionModel::appendFunctionCandidates(std::vector<std::size_t>& candidates,
                                                             std::size_t projectOrdinal, std::size_t visibleProject,
                                                             std::string_view namespaceName,
                                                             std::string_view functionName) const
{
    for (const std::size_t ordinal : findFunctions(visibleProject, namespaceName, functionName))
    {
        if (ordinal >= functions_.size())
        {
            continue;
        }
        if (visibleProject == projectOrdinal ||
            functions_[ordinal].accessibility == NamespaceFunctionAccessibility::Public)
        {
            candidates.push_back(ordinal);
        }
    }
}

std::vector<std::size_t> ProjectNamespaceFunctionModel::candidatesInNamespace(const ProjectNameLookup& nameLookup,
                                                                              std::size_t projectOrdinal,
                                                                              std::string_view namespaceName,
                                                                              std::string_view functionName) const
{
    // EN: Same set as asking functionsByName_ for this project and for every visible project; the
    //     result is sorted and unique, so the visit order does not matter.
    // ES: Mismo conjunto que preguntar a functionsByName_ por este proyecto y por cada proyecto
    //     visible; el resultado se ordena y es único, así que el orden de visita no importa.
    const std::span<const std::size_t> visible = visibleProjects(nameLookup, projectOrdinal);
    std::vector<std::size_t> candidates;
    for (const std::size_t ordinal : ordinalsInNamespace(functionsByNamespaceName_, namespaceName, functionName))
    {
        if (ordinal >= functions_.size())
        {
            continue;
        }
        const NamespaceFunctionSymbol& function = functions_[ordinal];
        if (symbolVisibleFrom(function.projectOrdinal, function.accessibility, projectOrdinal, visible))
        {
            candidates.push_back(ordinal);
        }
    }
    std::sort(candidates.begin(), candidates.end());
    candidates.erase(std::unique(candidates.begin(), candidates.end()), candidates.end());
    if constexpr (internal::kIndexShadowCheckEnabled)
    {
        std::vector<std::size_t> scanned;
        appendFunctionCandidates(scanned, projectOrdinal, projectOrdinal, namespaceName, functionName);
        for (const std::size_t visibleProject : visible)
        {
            if (visibleProject != projectOrdinal)
            {
                appendFunctionCandidates(scanned, projectOrdinal, visibleProject, namespaceName, functionName);
            }
        }
        std::sort(scanned.begin(), scanned.end());
        scanned.erase(std::unique(scanned.begin(), scanned.end()), scanned.end());
        if (scanned != candidates)
        {
            internal::reportIndexShadowMismatch("candidatesInNamespace", functionName);
        }
    }
    return candidates;
}

std::vector<std::size_t> ProjectNamespaceFunctionModel::extensionCandidatesInNamespace(
    const ProjectNameLookup& nameLookup, std::size_t projectOrdinal, std::string_view namespaceName,
    std::string_view functionName) const
{
    std::vector<std::size_t> candidates =
        candidatesInNamespace(nameLookup, projectOrdinal, namespaceName, functionName);
    std::erase_if(candidates,
                  [&](std::size_t ordinal)
                  {
                      return ordinal >= functions_.size() || !functions_[ordinal].isExtension;
                  });
    return candidates;
}

void ProjectNamespaceFunctionModel::appendStateCandidate(std::vector<std::size_t>& candidates,
                                                         std::size_t projectOrdinal, std::size_t visibleProject,
                                                         std::string_view namespaceName,
                                                         std::string_view stateName) const
{
    for (std::size_t ordinal = 0; ordinal < states_.size(); ++ordinal)
    {
        const auto& state = states_[ordinal];
        if (state.projectOrdinal == visibleProject && state.namespaceName == namespaceName && state.name == stateName &&
            (visibleProject == projectOrdinal || state.accessibility == NamespaceFunctionAccessibility::Public))
        {
            candidates.push_back(ordinal);
        }
    }
}

std::vector<std::size_t> ProjectNamespaceFunctionModel::stateCandidatesInNamespace(const ProjectNameLookup& nameLookup,
                                                                                   std::size_t projectOrdinal,
                                                                                   std::string_view namespaceName,
                                                                                   std::string_view stateName) const
{
    // Multiple states can be present when a C/C++ import collides with a NativeSharp state.
    // Keep both until semantic lookup can report ambiguity after lexical shadowing is considered.
    const std::span<const std::size_t> visible = visibleProjects(nameLookup, projectOrdinal);
    std::vector<std::size_t> candidates;
    for (const std::size_t ordinal : ordinalsInNamespace(statesByNamespaceName_, namespaceName, stateName))
    {
        if (ordinal >= states_.size())
        {
            continue;
        }
        const NamespaceStateSymbol& state = states_[ordinal];
        if (symbolVisibleFrom(state.projectOrdinal, state.accessibility, projectOrdinal, visible))
        {
            candidates.push_back(ordinal);
        }
    }
    std::sort(candidates.begin(), candidates.end());
    candidates.erase(std::unique(candidates.begin(), candidates.end()), candidates.end());
    if constexpr (internal::kIndexShadowCheckEnabled)
    {
        std::vector<std::size_t> scanned;
        appendStateCandidate(scanned, projectOrdinal, projectOrdinal, namespaceName, stateName);
        for (const std::size_t visibleProject : visible)
        {
            if (visibleProject != projectOrdinal)
            {
                appendStateCandidate(scanned, projectOrdinal, visibleProject, namespaceName, stateName);
            }
        }
        std::sort(scanned.begin(), scanned.end());
        scanned.erase(std::unique(scanned.begin(), scanned.end()), scanned.end());
        if (scanned != candidates)
        {
            internal::reportIndexShadowMismatch("stateCandidatesInNamespace", stateName);
        }
    }
    return candidates;
}

std::vector<std::size_t> ProjectNamespaceFunctionModel::resolveFunctionCandidates(
    const ProjectNameLookup& nameLookup, std::size_t projectOrdinal, std::string_view lexicalNamespace,
    const FunctionLookupEnvironment& environment, std::string_view written) const
{
    const std::size_t lastDot = written.find_last_of('.');
    const bool qualified = lastDot != std::string::npos;
    const std::string functionName = qualified ? std::string(written.substr(lastDot + 1)) : std::string(written);
    if (qualified)
    {
        const std::optional<std::string> resolvedNamespace = resolveNamespace(
            nameLookup, projectOrdinal, lexicalNamespace, environment, std::string(written.substr(0, lastDot)));
        return resolvedNamespace.has_value()
                   ? candidatesInNamespace(nameLookup, projectOrdinal, *resolvedNamespace, functionName)
                   : std::vector<std::size_t>{};
    }

    std::vector<std::size_t> candidates =
        candidatesInNamespace(nameLookup, projectOrdinal, lexicalNamespace, functionName);
    if (!candidates.empty())
    {
        return candidates;
    }
    for (const std::string& imported : environment.importedNamespaces)
    {
        std::vector<std::size_t> importedCandidates =
            candidatesInNamespace(nameLookup, projectOrdinal, imported, functionName);
        candidates.insert(candidates.end(), importedCandidates.begin(), importedCandidates.end());
    }
    std::sort(candidates.begin(), candidates.end());
    candidates.erase(std::unique(candidates.begin(), candidates.end()), candidates.end());
    if (candidates.empty() && !lexicalNamespace.empty())
    {
        candidates = candidatesInNamespace(nameLookup, projectOrdinal, "", functionName);
        std::erase_if(candidates,
                      [&](std::size_t ordinal)
                      {
                          return ordinal >= functions_.size() || functions_[ordinal].cppCanonicalIdentity.empty();
                      });
    }
    return candidates;
}

std::vector<std::size_t> ProjectNamespaceFunctionModel::resolveStateCandidates(
    const ProjectNameLookup& nameLookup, std::size_t projectOrdinal, std::string_view lexicalNamespace,
    const FunctionLookupEnvironment& environment, std::string_view written) const
{
    const std::size_t lastDot = written.find_last_of('.');
    const bool qualified = lastDot != std::string::npos;
    const std::string stateName = qualified ? std::string(written.substr(lastDot + 1)) : std::string(written);
    if (qualified)
    {
        const std::optional<std::string> resolvedNamespace = resolveNamespace(
            nameLookup, projectOrdinal, lexicalNamespace, environment, std::string(written.substr(0, lastDot)));
        if (resolvedNamespace.has_value())
        {
            return stateCandidatesInNamespace(nameLookup, projectOrdinal, *resolvedNamespace, stateName);
        }

        // A namespace imported only through C/C++ state may have no namespace
        // declaration or function in the NativeSharp namespace tree.
        const std::string writtenNamespace(written.substr(0, lastDot));
        const std::size_t firstDot = writtenNamespace.find('.');
        const auto alias = environment.aliases.find(writtenNamespace.substr(0, firstDot));
        std::vector<std::size_t> candidates;
        if (alias != environment.aliases.end())
        {
            const std::string expanded =
                alias->second + (firstDot == std::string::npos ? std::string{} : writtenNamespace.substr(firstDot));
            candidates = stateCandidatesInNamespace(nameLookup, projectOrdinal, expanded, stateName);
        }
        else
        {
            candidates = stateCandidatesInNamespace(nameLookup, projectOrdinal, writtenNamespace, stateName);
            if (candidates.empty())
            {
                for (const std::string& imported : environment.importedNamespaces)
                {
                    const auto found = stateCandidatesInNamespace(
                        nameLookup, projectOrdinal,
                        imported.empty() ? writtenNamespace : imported + "." + writtenNamespace, stateName);
                    candidates.insert(candidates.end(), found.begin(), found.end());
                }
            }
        }
        std::sort(candidates.begin(), candidates.end());
        candidates.erase(std::unique(candidates.begin(), candidates.end()), candidates.end());
        return candidates;
    }

    std::vector<std::size_t> candidates =
        stateCandidatesInNamespace(nameLookup, projectOrdinal, lexicalNamespace, stateName);
    if (!candidates.empty())
    {
        return candidates;
    }
    for (const std::string& imported : environment.importedNamespaces)
    {
        std::vector<std::size_t> importedCandidates =
            stateCandidatesInNamespace(nameLookup, projectOrdinal, imported, stateName);
        candidates.insert(candidates.end(), importedCandidates.begin(), importedCandidates.end());
    }
    std::sort(candidates.begin(), candidates.end());
    candidates.erase(std::unique(candidates.begin(), candidates.end()), candidates.end());
    if (candidates.empty() && !lexicalNamespace.empty())
    {
        candidates = stateCandidatesInNamespace(nameLookup, projectOrdinal, "", stateName);
        std::erase_if(candidates,
                      [&](std::size_t ordinal)
                      {
                          return ordinal >= states_.size() ||
                                 (!states_[ordinal].isCppExternal && !states_[ordinal].isCppEnumConstant);
                      });
    }
    return candidates;
}

void ProjectNamespaceFunctionModel::bindExtensionReference(const ProjectNameLookup& nameLookup,
                                                           const ProjectSyntaxUnit& unit, const ast::AstNode* node,
                                                           std::string_view lexicalNamespace,
                                                           const FunctionLookupEnvironment& environment)
{
    if (node->kind() != ast::AstNodeKind::MemberExpression || node->first() == nullptr || node->text().empty())
    {
        return;
    }
    std::vector<std::size_t> candidates =
        extensionCandidatesInNamespace(nameLookup, unit.projectOrdinal(), lexicalNamespace, node->text());
    for (const std::string& imported : environment.importedNamespaces)
    {
        std::vector<std::size_t> importedCandidates =
            extensionCandidatesInNamespace(nameLookup, unit.projectOrdinal(), imported, node->text());
        candidates.insert(candidates.end(), importedCandidates.begin(), importedCandidates.end());
    }
    // X2: a C++ member function template specialization is the member it is, from any namespace; the receiver
    //     type still selects it. / Es el miembro que es, desde cualquier namespace; el tipo del receptor la elige.
    if (!cppExtensionFunctionsByName_.empty())
    {
        if (const auto found = cppExtensionFunctionsByName_.find(node->text());
            found != cppExtensionFunctionsByName_.end())
        {
            candidates.insert(candidates.end(), found->second.begin(), found->second.end());
        }
    }
    std::sort(candidates.begin(), candidates.end());
    candidates.erase(std::unique(candidates.begin(), candidates.end()), candidates.end());
    if (candidates.empty())
    {
        return;
    }

    NamespaceFunctionReferenceBinding binding;
    binding.calleeSyntax = node;
    binding.projectOrdinal = unit.projectOrdinal();
    binding.fileId = unit.fileId();
    binding.lexicalNamespace = lexicalNamespace;
    binding.writtenName = node->text();
    binding.candidateFunctionOrdinals = std::move(candidates);
    binding.extension = true;
    binding.receiverSyntax = node->first();
    extensionBindingBySyntax_.emplace(extensionSourceIdentity(node), extensionBindings_.size());
    extensionBindings_.push_back(std::move(binding));
}

void ProjectNamespaceFunctionModel::captureCppFunctionDemand(const ProjectNameLookup& nameLookup,
                                                             const ProjectSyntaxUnit& unit, const ast::AstNode* syntax,
                                                             std::string_view lexicalNamespace,
                                                             const FunctionLookupEnvironment& environment,
                                                             std::string_view written, bool directCall)
{
    CppFunctionDemand demand{unit.projectOrdinal(),
                             unit.fileId(),
                             syntax,
                             std::string(written),
                             std::string(lexicalNamespace),
                             environment.importedNamespaces,
                             environment.aliases,
                             directCall,
                             {},
                             {},
                             {}};
    const std::size_t dot = written.find_last_of('.');
    demand.lookupName = std::string(dot == std::string_view::npos ? written : written.substr(dot + 1));
    if (dot == std::string_view::npos)
    {
        demand.lookupNamespaces.emplace_back(lexicalNamespace);
        for (const auto& imported : environment.importedNamespaces)
        {
            if (std::find(demand.lookupNamespaces.begin(), demand.lookupNamespaces.end(), imported) ==
                demand.lookupNamespaces.end())
            {
                demand.lookupNamespaces.push_back(imported);
            }
        }
        if (std::find(demand.lookupNamespaces.begin(), demand.lookupNamespaces.end(), std::string{}) ==
            demand.lookupNamespaces.end())
        {
            demand.lookupNamespaces.emplace_back();
        }
    }
    else
    {
        const std::string writtenNamespace(written.substr(0, dot));
        if (const auto resolved =
                resolveNamespace(nameLookup, unit.projectOrdinal(), lexicalNamespace, environment, writtenNamespace))
        {
            demand.lookupNamespaces.push_back(*resolved);
        }
        else
        {
            // A precompiled dependency may be the first declaration of this namespace.
            // Capture possible lookup paths; normal visibility and binding still decide which one exists.
            const auto firstDot = writtenNamespace.find('.');
            const auto alias = environment.aliases.find(writtenNamespace.substr(0, firstDot));
            if (alias != environment.aliases.end())
            {
                demand.lookupNamespaces.push_back(alias->second + (firstDot == std::string::npos
                                                                       ? std::string{}
                                                                       : writtenNamespace.substr(firstDot)));
            }
            else
            {
                auto segments = splitName(lexicalNamespace);
                while (true)
                {
                    const auto prefix = joinName(segments);
                    demand.lookupNamespaces.push_back(prefix.empty() ? writtenNamespace
                                                                     : prefix + "." + writtenNamespace);
                    if (segments.empty())
                    {
                        break;
                    }
                    segments.pop_back();
                }
                for (const auto& imported : environment.importedNamespaces)
                {
                    const std::string candidate =
                        imported.empty() ? writtenNamespace : imported + "." + writtenNamespace;
                    if (std::find(demand.lookupNamespaces.begin(), demand.lookupNamespaces.end(), candidate) ==
                        demand.lookupNamespaces.end())
                    {
                        demand.lookupNamespaces.push_back(candidate);
                    }
                }
            }
        }
    }
    demand.visibleProjects.push_back(unit.projectOrdinal());
    for (const auto visible : visibleProjects(nameLookup, unit.projectOrdinal()))
    {
        if (std::find(demand.visibleProjects.begin(), demand.visibleProjects.end(), visible) ==
            demand.visibleProjects.end())
        {
            demand.visibleProjects.push_back(visible);
        }
    }
    cppFunctionDemands_.push_back(std::move(demand));
}

void ProjectNamespaceFunctionModel::bindCallReference(const ProjectNameLookup& nameLookup,
                                                      const ProjectSyntaxUnit& unit, const ast::AstNode* node,
                                                      std::string_view lexicalNamespace,
                                                      const FunctionLookupEnvironment& environment,
                                                      std::unordered_set<const ast::AstNode*>& directCallCallees)
{
    if (node->kind() != ast::AstNodeKind::CallExpression || node->first() == nullptr)
    {
        return;
    }
    // A direct callee already receives a binding keyed by the CallExpression below.
    // Do not register the same spelling again as a first-class callable value when
    // the recursive walk reaches its Identifier/MemberExpression node. Its receiver
    // is still walked normally, so namespace-state/object expressions are preserved.
    directCallCallees.insert(node->first());
    const std::optional<std::string> written = expressionName(node->first());
    if (!written.has_value())
    {
        return;
    }
    if (captureCppFunctionDemands_)
    {
        captureCppFunctionDemand(nameLookup, unit, node, lexicalNamespace, environment, *written, true);
    }
    std::vector<std::size_t> candidates =
        resolveFunctionCandidates(nameLookup, unit.projectOrdinal(), lexicalNamespace, environment, *written);
    if (candidates.empty())
    {
        return;
    }

    NamespaceFunctionReferenceBinding binding;
    binding.callSyntax = node;
    binding.calleeSyntax = node->first();
    binding.projectOrdinal = unit.projectOrdinal();
    binding.fileId = unit.fileId();
    binding.lexicalNamespace = lexicalNamespace;
    binding.writtenName = *written;
    binding.qualified = written->find_last_of('.') != std::string::npos;
    binding.candidateFunctionOrdinals = std::move(candidates);
    referenceBindingBySyntax_.emplace(node, referenceBindings_.size());
    referenceBindings_.push_back(std::move(binding));
}

void ProjectNamespaceFunctionModel::bindFunctionValueReference(
    const ProjectNameLookup& nameLookup, const ProjectSyntaxUnit& unit, const ast::AstNode* node,
    std::string_view lexicalNamespace, const FunctionLookupEnvironment& environment, std::string_view written,
    const std::unordered_set<const ast::AstNode*>& directCallCallees)
{
    // Calls are not the only consumers of a function name: assignment to a
    // delegate and a target-typed argument both need the same overload set. A
    // direct call was already bound by its parent CallExpression.
    if (directCallCallees.contains(node))
    {
        return;
    }
    if (captureCppFunctionDemands_)
    {
        captureCppFunctionDemand(nameLookup, unit, node, lexicalNamespace, environment, written, false);
    }
    std::vector<std::size_t> candidates =
        resolveFunctionCandidates(nameLookup, unit.projectOrdinal(), lexicalNamespace, environment, written);
    if (candidates.empty())
    {
        return;
    }

    NamespaceFunctionReferenceBinding binding;
    binding.calleeSyntax = node;
    binding.projectOrdinal = unit.projectOrdinal();
    binding.fileId = unit.fileId();
    binding.lexicalNamespace = lexicalNamespace;
    binding.writtenName = written;
    binding.qualified = written.find_last_of('.') != std::string::npos;
    binding.candidateFunctionOrdinals = std::move(candidates);
    referenceBindingBySyntax_.emplace(node, referenceBindings_.size());
    referenceBindings_.push_back(std::move(binding));
}

void ProjectNamespaceFunctionModel::bindStateReference(const ProjectNameLookup& nameLookup,
                                                       const ProjectSyntaxUnit& unit, const ast::AstNode* node,
                                                       std::string_view lexicalNamespace,
                                                       const FunctionLookupEnvironment& environment,
                                                       std::string_view written)
{
    std::vector<std::size_t> candidates =
        resolveStateCandidates(nameLookup, unit.projectOrdinal(), lexicalNamespace, environment, written);
    if (candidates.empty())
    {
        return;
    }

    NamespaceStateReferenceBinding binding;
    binding.expressionSyntax = node;
    binding.projectOrdinal = unit.projectOrdinal();
    binding.fileId = unit.fileId();
    binding.lexicalNamespace = lexicalNamespace;
    binding.writtenName = written;
    binding.qualified = written.find_last_of('.') != std::string::npos;
    binding.candidateStateOrdinals = std::move(candidates);
    stateReferenceBindingBySyntax_.emplace(node, stateReferenceBindings_.size());
    stateReferenceBindings_.push_back(std::move(binding));
}

void ProjectNamespaceFunctionModel::bindValueReferences(
    const ProjectNameLookup& nameLookup, const ProjectSyntaxUnit& unit, const ast::AstNode* node,
    std::string_view lexicalNamespace, const FunctionLookupEnvironment& environment,
    const std::unordered_set<const ast::AstNode*>& directCallCallees)
{
    if (node->kind() != ast::AstNodeKind::IdentifierExpression && node->kind() != ast::AstNodeKind::MemberExpression)
    {
        return;
    }
    const std::optional<std::string> written = expressionName(node);
    if (!written.has_value())
    {
        return;
    }
    bindFunctionValueReference(nameLookup, unit, node, lexicalNamespace, environment, *written, directCallCallees);
    bindStateReference(nameLookup, unit, node, lexicalNamespace, environment, *written);
}

bool ProjectNamespaceFunctionModel::scheduleNamespaceNodeScope(const ast::AstNode* node, std::size_t namespaceIndex,
                                                               std::size_t environmentIndex,
                                                               std::vector<std::string>& lexicalNamespaces,
                                                               std::vector<WalkWork>& work) const
{
    if (node->kind() != ast::AstNodeKind::NamespaceDeclaration)
    {
        return false;
    }
    std::string nestedNamespace = lexicalNamespaces[namespaceIndex];
    for (const std::string& segment : splitName(node->text()))
    {
        if (!nestedNamespace.empty())
        {
            nestedNamespace.push_back('.');
        }
        nestedNamespace += segment;
    }
    const std::size_t nestedNamespaceIndex = lexicalNamespaces.size();
    lexicalNamespaces.push_back(std::move(nestedNamespace));
    work.push_back(WalkWork{WalkKind::Scope, node, nestedNamespaceIndex, environmentIndex});
    return true;
}

void ProjectNamespaceFunctionModel::scheduleNamespaceNodeChildren(const ast::AstNode* node, std::size_t namespaceIndex,
                                                                  std::size_t environmentIndex,
                                                                  std::vector<WalkWork>& work) const
{
    const std::vector<ast::AstNode*>& children = node->children();
    for (auto iterator = children.rbegin(); iterator != children.rend(); ++iterator)
    {
        work.push_back(WalkWork{WalkKind::Node, *iterator, namespaceIndex, environmentIndex});
    }
    work.push_back(WalkWork{WalkKind::Node, node->third(), namespaceIndex, environmentIndex});
    work.push_back(WalkWork{WalkKind::Node, node->second(), namespaceIndex, environmentIndex});
    work.push_back(WalkWork{WalkKind::Node, node->first(), namespaceIndex, environmentIndex});
}

void ProjectNamespaceFunctionModel::walkNamespaceScope(
    const ProjectNameLookup& nameLookup, const ProjectSyntaxUnit& unit, const ast::AstNode* scopeNode,
    std::size_t namespaceIndex, std::size_t inheritedEnvironmentIndex, std::vector<std::string>& lexicalNamespaces,
    std::vector<FunctionLookupEnvironment>& environments, std::vector<WalkWork>& work)
{
    if (scopeNode == nullptr)
    {
        return;
    }
    const std::string lexicalNamespace = lexicalNamespaces[namespaceIndex];
    const std::size_t environmentIndex = environments.size();
    environments.push_back(environments[inheritedEnvironmentIndex]);
    FunctionLookupEnvironment& environment = environments[environmentIndex];
    for (const ast::AstNode* child : scopeNode->children())
    {
        if (child == nullptr)
        {
            continue;
        }
        if (child->kind() == ast::AstNodeKind::UsingNamespaceDirective)
        {
            const std::optional<std::string> resolved =
                resolveNamespace(nameLookup, unit.projectOrdinal(), lexicalNamespace, environment, child->text());
            if (resolved.has_value() &&
                std::find(environment.importedNamespaces.begin(), environment.importedNamespaces.end(), *resolved) ==
                    environment.importedNamespaces.end())
            {
                environment.importedNamespaces.push_back(*resolved);
            }
        }
        else if (child->kind() == ast::AstNodeKind::UsingAliasDirective && !child->auxiliaryText().empty())
        {
            const std::optional<std::string> resolved = resolveNamespace(
                nameLookup, unit.projectOrdinal(), lexicalNamespace, environment, child->auxiliaryText());
            if (resolved.has_value())
            {
                environment.aliases[child->text()] = *resolved;
            }
        }
    }

    if (scopeNode->range().isValid())
    {
        completionScopes_.push_back(NamespaceCompletionScope{unit.fileId(), scopeNode->range(), unit.projectOrdinal(),
                                                             lexicalNamespace, environment.importedNamespaces,
                                                             environment.aliases});
    }
    const std::vector<ast::AstNode*>& children = scopeNode->children();
    for (auto iterator = children.rbegin(); iterator != children.rend(); ++iterator)
    {
        const ast::AstNode* child = *iterator;
        if (child == nullptr || child->kind() == ast::AstNodeKind::UsingNamespaceDirective ||
            child->kind() == ast::AstNodeKind::UsingAliasDirective)
        {
            continue;
        }
        if (child->kind() == ast::AstNodeKind::NamespaceDeclaration)
        {
            const std::vector<std::string> segments = splitName(child->text());
            std::string nestedNamespace = lexicalNamespace;
            for (const std::string& segment : segments)
            {
                if (!nestedNamespace.empty())
                {
                    nestedNamespace.push_back('.');
                }
                nestedNamespace += segment;
            }
            const std::size_t nestedNamespaceIndex = lexicalNamespaces.size();
            lexicalNamespaces.push_back(std::move(nestedNamespace));
            work.push_back(WalkWork{WalkKind::Scope, child, nestedNamespaceIndex, environmentIndex});
        }
        else
        {
            work.push_back(WalkWork{WalkKind::Node, child, namespaceIndex, environmentIndex});
        }
    }
}

void ProjectNamespaceFunctionModel::walkNamespaceNode(
    const ProjectNameLookup& nameLookup, const ProjectSyntaxUnit& unit, const ast::AstNode* node,
    std::size_t namespaceIndex, std::size_t environmentIndex, std::vector<std::string>& lexicalNamespaces,
    std::vector<FunctionLookupEnvironment>& environments, std::vector<WalkWork>& work,
    std::unordered_set<const ast::AstNode*>& visited, std::unordered_set<const ast::AstNode*>& directCallCallees)
{
    if (node == nullptr || !visited.insert(node).second)
    {
        return;
    }
    const std::string lexicalNamespace = lexicalNamespaces[namespaceIndex];
    const FunctionLookupEnvironment& environment = environments[environmentIndex];
    if (scheduleNamespaceNodeScope(node, namespaceIndex, environmentIndex, lexicalNamespaces, work))
    {
        return;
    }
    bindExtensionReference(nameLookup, unit, node, lexicalNamespace, environment);
    bindCallReference(nameLookup, unit, node, lexicalNamespace, environment, directCallCallees);
    // EN: T10-016. A binary or unary operator may resolve to a C++ free operator function, so it is demanded
    //     like a call to `operator<op>`; the C++ provider adds the namespaces that declare that operator.
    // ES: T10-016. Un operador binario o unario puede resolverse con una funcion operador libre C++, asi que
    //     se demanda como una llamada a `operator<op>`; el proveedor C++ agrega los namespaces que lo declaran.
    if (captureCppFunctionDemands_ &&
        (node->kind() == ast::AstNodeKind::BinaryExpression || node->kind() == ast::AstNodeKind::UnaryExpression))
    {
        if (node->kind() == ast::AstNodeKind::UnaryExpression && node->auxiliaryText() == "arrow")
        {
            captureCppFunctionDemand(nameLookup, unit, node, lexicalNamespace, environment, "operator->", false);
        }
        else if (const auto spelling = cppOperatorSpelling(node->tokenKind()); !spelling.empty())
        {
            captureCppFunctionDemand(nameLookup, unit, node, lexicalNamespace, environment,
                                     "operator" + std::string(spelling), false);
        }
    }
    // X2-08: `o(args)` may call a C++ `operator()`. / `o(args)` puede llamar un `operator()` C++.
    if (captureCppFunctionDemands_ && node->kind() == ast::AstNodeKind::CallExpression && node->first() != nullptr &&
        node->first()->kind() != ast::AstNodeKind::MemberExpression)
    {
        captureCppFunctionDemand(nameLookup, unit, node, lexicalNamespace, environment, "operator()", false);
    }
    // EN: Item 11.4. `a op= b` may resolve to a C++ `operator op=`, so it is demanded too.
    // ES: Item 11.4. `a op= b` puede resolverse con un `operator op=` de C++, asi que tambien se demanda.
    // X2-05: `o = value` may call the operator= of a C++ record. / Puede llamar el operator= de un record C++.
    if (captureCppFunctionDemands_ && node->kind() == ast::AstNodeKind::AssignmentExpression &&
        node->tokenKind() == lexer::TokenKind::Equal)
    {
        captureCppFunctionDemand(nameLookup, unit, node, lexicalNamespace, environment, "operator=", false);
    }
    if (captureCppFunctionDemands_ && node->kind() == ast::AstNodeKind::AssignmentExpression)
    {
        if (const auto base = lexer::compoundAssignmentBaseOperator(node->tokenKind());
            base != lexer::TokenKind::Invalid)
        {
            if (const auto spelling = cppOperatorSpelling(base); !spelling.empty())
            {
                captureCppFunctionDemand(nameLookup, unit, node, lexicalNamespace, environment,
                                         "operator" + std::string(spelling) + "=", false);
            }
        }
    }
    bindValueReferences(nameLookup, unit, node, lexicalNamespace, environment, directCallCallees);
    scheduleNamespaceNodeChildren(node, namespaceIndex, environmentIndex, work);
}

void ProjectNamespaceFunctionModel::bindNamespaceReferencesInUnit(const ProjectNameLookup& nameLookup,
                                                                  const ProjectSyntaxUnit& unit)
{
    std::unordered_set<const ast::AstNode*> visited;
    std::unordered_set<const ast::AstNode*> directCallCallees;
    std::vector<std::string> lexicalNamespaces{std::string{}};
    std::vector<FunctionLookupEnvironment> environments{FunctionLookupEnvironment{}};
    // EN: T19-039. The C conversions of the `_Complex` carriers have no written name: any expression may need one,
    //     so each unit demands them once (ClangSession::declareCComplexOperators).
    // ES: T19-039. Las conversiones C de los portadores `_Complex` no tienen nombre escrito: cualquier expresion
    //     puede necesitar una, asi que cada unidad las demanda una vez (ClangSession::declareCComplexOperators).
    if (captureCppFunctionDemands_ && unit.syntaxTree() != nullptr)
    {
        for (const char* name : {"__nsc_complex_cv", "__nsc_complex_as_Addition", "__nsc_complex_as_Subtraction",
                                 "__nsc_complex_as_Multiply", "__nsc_complex_as_Division"})
        {
            captureCppFunctionDemand(nameLookup, unit, unit.syntaxTree(), {}, environments.front(), name, false);
        }
    }
    std::vector<WalkWork> work;
    work.push_back(WalkWork{WalkKind::Scope, unit.syntaxTree(), 0U, 0U});
    while (!work.empty())
    {
        const WalkWork current = work.back();
        work.pop_back();
        if (current.kind == WalkKind::Scope)
        {
            walkNamespaceScope(nameLookup, unit, current.node, current.namespaceIndex, current.environmentIndex,
                               lexicalNamespaces, environments, work);
        }
        else
        {
            walkNamespaceNode(nameLookup, unit, current.node, current.namespaceIndex, current.environmentIndex,
                              lexicalNamespaces, environments, work, visited, directCallCallees);
        }
    }
}

void ProjectNamespaceFunctionModel::bindNamespaceReferences(const ProjectNameLookup& nameLookup,
                                                            std::span<const std::unique_ptr<ProjectSyntaxUnit>> units)
{
    for (const std::unique_ptr<ProjectSyntaxUnit>& unitPointer : units)
    {
        if (unitPointer == nullptr || unitPointer->syntaxTree() == nullptr)
        {
            continue;
        }
        bindNamespaceReferencesInUnit(nameLookup, *unitPointer);
    }
}

bool ProjectNamespaceFunctionModel::build(const ProjectNameLookup& nameLookup, const ProjectMemberModel& memberModel,
                                          std::span<const std::unique_ptr<ProjectSyntaxUnit>> units,
                                          diagnostics::DiagnosticEngine& diagnostics,
                                          const ProjectGenericModel* genericModel)
{
    resetBuildState();
    const std::size_t initialErrorCount = diagnostics.errorCount();
    std::unordered_map<std::string, std::size_t> symbolByIdentity;
    std::unordered_map<std::string, std::size_t> exportedCByName;
    collectNamespaceFunctions(nameLookup, memberModel, diagnostics, genericModel, symbolByIdentity, exportedCByName);
    for (const auto& function : cppImportedFunctions_)
    {
        const auto modules = nameLookup.modules();
        if (function.projectOrdinal >= modules.size() || !modules[function.projectOrdinal] ||
            modules[function.projectOrdinal]->moduleName() != function.moduleName)
        {
            diagnostics.report(diagnostics::DiagnosticId::InvalidType, diagnostics::DiagnosticSeverity::Error,
                               function.range, "imported C/C++ function has an invalid project owner");
            continue;
        }
        const std::size_t ordinal = functions_.size();
        functions_.push_back(function);
        indexImportedFunction(ordinal); // AB0 S3b (T216): the loop that was here, unchanged.
    }
    // Derive source generator effects after declarations and their definition
    // are merged. Iterator-returning factories and imported declarations keep
    // their existing ordinary-call semantics.
    for (NamespaceFunctionSymbol& function : functions_)
    {
        if (!function.isPrecompiled && !function.isExternC && function.definitionSyntax != nullptr &&
            language::asyncIteratorInnerTypeKey(function.declaredTypeKey).has_value() &&
            containsNamespaceGeneratorYield(function.definitionSyntax->first()))
        {
            function.effects = function.effects.with(sema::Effect::Generator).with(sema::Effect::Async);
        }
    }
    buildExtensionFunctionIndex();
    collectNamespaceStates(nameLookup, memberModel, units, diagnostics);
    for (const auto& state : cppImportedStates_)
    {
        const auto modules = nameLookup.modules();
        if (state.projectOrdinal >= modules.size() || !modules[state.projectOrdinal] ||
            modules[state.projectOrdinal]->moduleName() != state.moduleName)
        {
            diagnostics.report(diagnostics::DiagnosticId::InvalidType, diagnostics::DiagnosticSeverity::Error,
                               state.range, "imported C/C++ global has an invalid project owner");
            continue;
        }
        const auto key = nameLookupKey(state.projectOrdinal, state.namespaceName, state.name);
        // NativeSharp and C/C++ declarations can share a spelling. They remain
        // separate candidates; the existing lookup reports ambiguity only on use.
        stateByName_.emplace(key, states_.size());
        statesByNamespaceName_[state.namespaceName][state.name].push_back(states_.size());
        states_.push_back(state);
    }
    bindNamespaceReferences(nameLookup, units);
    built_ = diagnostics.errorCount() == initialErrorCount;
    return built_;
}

bool ProjectNamespaceFunctionModel::bindPrecompiledEscapeSummaries(
    std::span<const PrecompiledNamespaceFunctionIdentity> identities, std::string& error)
{
    error.clear();
    if (!built_)
    {
        error = "precompiled namespace-function escape summaries require a completed model";
        return false;
    }
    // Identities by (module, namespace, name, signature), built once instead of scanning every
    // identity for each precompiled function. The tuple compares the four strings exactly and
    // emplace keeps the first identity of a key, the one find_if returned.
    using IdentityKey = std::tuple<std::string_view, std::string_view, std::string_view, std::string_view>;
    std::map<IdentityKey, const PrecompiledNamespaceFunctionIdentity*> identityIndex;
    for (const PrecompiledNamespaceFunctionIdentity& identity : identities)
    {
        identityIndex.emplace(
            IdentityKey(identity.moduleName, identity.namespaceName, identity.name, identity.signatureKey), &identity);
    }
    for (NamespaceFunctionSymbol& function : functions_)
    {
        if (!function.isPrecompiled)
        {
            continue;
        }
        const auto found = identityIndex.find(
            IdentityKey(function.moduleName, function.namespaceName, function.name, function.signatureKey));
        if constexpr (internal::kIndexShadowCheckEnabled)
        {
            const auto scanned = std::ranges::find_if(identities,
                                                      [&](const auto& identity)
                                                      {
                                                          return identity.moduleName == function.moduleName &&
                                                                 identity.namespaceName == function.namespaceName &&
                                                                 identity.name == function.name &&
                                                                 identity.signatureKey == function.signatureKey;
                                                      });
            const PrecompiledNamespaceFunctionIdentity* scannedIdentity =
                scanned == identities.end() ? nullptr : &*scanned;
            if (scannedIdentity != (found == identityIndex.end() ? nullptr : found->second))
            {
                internal::reportIndexShadowMismatch("bindPrecompiledEscapeSummaries", function.signatureKey);
            }
        }
        if (found == identityIndex.end())
        {
            error = "precompiled namespace function '" + function.moduleName + "::" + function.namespaceName + "." +
                    function.signatureKey + "' has no escape contract in NSMETA";
            return false;
        }
        function.parameterEscapeSummary = found->second->parameterEscapeSummary;
        if (!function.parameterEscapeSummary.empty() &&
            function.parameterEscapeSummary.size() != function.parameters.size())
        {
            error = "precompiled namespace function '" + function.moduleName + "::" + function.namespaceName + "." +
                    function.signatureKey + "' has an invalid escape-summary parameter count";
            return false;
        }
    }
    return true;
}

std::span<const NamespaceFunctionSymbol> ProjectNamespaceFunctionModel::functions() const noexcept
{
    return functions_;
}

std::span<const NamespaceStateSymbol> ProjectNamespaceFunctionModel::states() const noexcept
{
    return states_;
}

const NamespaceStateSymbol* ProjectNamespaceFunctionModel::findState(std::size_t projectOrdinal,
                                                                     std::string_view namespaceName,
                                                                     std::string_view name) const noexcept
{
    const auto found = stateByName_.find(nameLookupKey(projectOrdinal, namespaceName, name));
    if (found == stateByName_.end() || found->second >= states_.size())
    {
        return nullptr;
    }
    return &states_[found->second];
}

std::span<const std::size_t> ProjectNamespaceFunctionModel::findFunctions(std::size_t projectOrdinal,
                                                                          std::string_view namespaceName,
                                                                          std::string_view name) const noexcept
{
    const auto found = functionsByName_.find(nameLookupKey(projectOrdinal, namespaceName, name));
    if (found == functionsByName_.end())
    {
        return {};
    }
    return found->second;
}

std::span<const std::size_t>
ProjectNamespaceFunctionModel::extensionFunctionsNamed(std::string_view name) const noexcept
{
    const auto found = extensionFunctionsByName_.find(name);
    return found == extensionFunctionsByName_.end() ? std::span<const std::size_t>{}
                                                    : std::span<const std::size_t>(found->second);
}

bool ProjectNamespaceFunctionModel::hasExtensionFunctionIndex() const noexcept
{
    return extensionFunctionIndexBuilt_;
}

const NamespaceFunctionReferenceBinding*
ProjectNamespaceFunctionModel::referenceBinding(const ast::AstNode* callSyntax) const noexcept
{
    const auto found = referenceBindingBySyntax_.find(callSyntax);
    if (found == referenceBindingBySyntax_.end())
    {
        return nullptr;
    }
    return &referenceBindings_[found->second];
}

const NamespaceFunctionReferenceBinding*
ProjectNamespaceFunctionModel::extensionBinding(const ast::AstNode* memberSyntax) const noexcept
{
    const auto found = extensionBindingBySyntax_.find(extensionSourceIdentity(memberSyntax));
    if (found == extensionBindingBySyntax_.end())
    {
        return nullptr;
    }
    return &extensionBindings_[found->second];
}

std::span<const NamespaceFunctionReferenceBinding> ProjectNamespaceFunctionModel::referenceBindings() const noexcept
{
    return referenceBindings_;
}

const NamespaceStateReferenceBinding*
ProjectNamespaceFunctionModel::stateReferenceBinding(const ast::AstNode* expressionSyntax) const noexcept
{
    const auto found = stateReferenceBindingBySyntax_.find(expressionSyntax);
    if (found == stateReferenceBindingBySyntax_.end())
    {
        return nullptr;
    }
    return &stateReferenceBindings_[found->second];
}

std::span<const NamespaceStateReferenceBinding> ProjectNamespaceFunctionModel::stateReferenceBindings() const noexcept
{
    return stateReferenceBindings_;
}

std::span<const NamespaceCompletionScope> ProjectNamespaceFunctionModel::completionScopes() const noexcept
{
    return completionScopes_;
}

bool ProjectNamespaceFunctionModel::isBuilt() const noexcept
{
    return built_;
}
} // namespace nativesharp::frontend
