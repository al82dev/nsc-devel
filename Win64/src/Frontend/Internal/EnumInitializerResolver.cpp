#include "EnumInitializerResolver.h"

#include "nativesharp/Frontend/EnumUnderlyingType.h"

#include <utility>

namespace nativesharp::frontend::internal
{
EnumInitializerResolver::EnumInitializerResolver(const ProjectMemberModel& members, const ProjectNameLookup& names,
                                                 std::function<void(std::size_t)> collectEnum) noexcept
    : members_(members), names_(names), collectEnum_(std::move(collectEnum))
{
}

std::optional<std::size_t>
EnumInitializerResolver::resolveConstantMember(const ast::AstNode* syntax,
                                               std::optional<std::size_t> declaringTypeOrdinal) const
{
    // EN: EI1. `E.Member` names a constant of the enum E (C# allows `(int)OtherEnum.X` in an enum initializer). The
    //     receiver is resolved by the name lookup as any type name written there; E is collected first if needed.
    // ES: EI1. `E.Member` nombra una constante del enum E. El receptor lo resuelve la busqueda de nombres; E se
    //     recoge antes si hace falta.
    if (syntax != nullptr && syntax->kind() == ast::AstNodeKind::MemberExpression && syntax->first() != nullptr &&
        !syntax->text().empty())
    {
        const ExpressionTypeNameBinding* binding = names_.expressionTypeBinding(syntax->first());
        if (binding == nullptr || binding->candidateTypeOrdinals.size() != 1U)
        {
            return std::nullopt;
        }
        const std::size_t enumOrdinal = binding->candidateTypeOrdinals.front();
        if (enumOrdinal >= names_.namedTypes().size() ||
            names_.namedTypes()[enumOrdinal].kind != NamedTypeDeclarationKind::Enum)
        {
            return std::nullopt;
        }
        if (collectEnum_)
        {
            collectEnum_(enumOrdinal);
        }
        const std::span<const std::size_t> found = members_.findMembers(enumOrdinal, syntax->text());
        if (found.size() != 1)
        {
            return std::nullopt;
        }
        return found.front();
    }
    if (syntax == nullptr || !declaringTypeOrdinal.has_value() ||
        syntax->kind() != ast::AstNodeKind::IdentifierExpression)
    {
        return std::nullopt;
    }

    const std::span<const std::size_t> candidates = members_.findMembers(*declaringTypeOrdinal, syntax->text());
    if (candidates.size() != 1)
    {
        return std::nullopt;
    }
    return candidates.front();
}

bool EnumInitializerResolver::describeConstantMember(std::size_t memberOrdinal, bool& isEnumConstant,
                                                     std::int64_t& enumConstantValue,
                                                     std::string& enumUnderlyingTypeKey,
                                                     const ast::AstNode*& initializer, std::string& declaredTypeKey,
                                                     std::optional<std::size_t>& declaringTypeOrdinal) const
{
    if (memberOrdinal >= members_.members().size())
    {
        return false;
    }
    const ClassMemberSymbol& member = members_.members()[memberOrdinal];
    if (!member.isEnumConstant || member.declaringTypeOrdinal >= names_.namedTypes().size())
    {
        return false;
    }

    isEnumConstant = true;
    enumConstantValue = member.enumConstantValue;
    enumUnderlyingTypeKey = std::string(
        ::nativesharp::frontend::enumUnderlyingTypeKey(names_.namedTypes()[member.declaringTypeOrdinal].syntax));
    initializer = nullptr;
    declaredTypeKey = member.declaredTypeKey;
    declaringTypeOrdinal = member.declaringTypeOrdinal;
    return true;
}

std::string EnumInitializerResolver::resolveTypeKey(const ast::TypeSyntax* typeSyntax) const
{
    return members_.canonicalTypeKey(typeSyntax, names_);
}
} // namespace nativesharp::frontend::internal
