#include "nativesharp/AST/AstNodeKind.h"

namespace nativesharp::ast
{
namespace
{
std::string_view astNodeKindNamePart1(AstNodeKind kind) noexcept
{
    switch (kind)
    {
#define NS_AST_KIND(name)                                                                                              \
    case AstNodeKind::name:                                                                                            \
        return #name
        NS_AST_KIND(CompilationUnit);
        NS_AST_KIND(NamespaceDeclaration);
        NS_AST_KIND(UsingNamespaceDirective);
        NS_AST_KIND(UsingAliasDirective);
        NS_AST_KIND(FunctionDeclaration);
        NS_AST_KIND(ParameterDeclaration);
        NS_AST_KIND(GlobalVariableDeclaration);
        NS_AST_KIND(StructDeclaration);
        NS_AST_KIND(ClassDeclaration);
        NS_AST_KIND(InterfaceDeclaration);
        NS_AST_KIND(DelegateDeclaration);
        NS_AST_KIND(FieldDeclaration);
        NS_AST_KIND(MethodDeclaration);
        NS_AST_KIND(ConstructorDeclaration);
        NS_AST_KIND(DestructorDeclaration);
        NS_AST_KIND(PropertyDeclaration);
        NS_AST_KIND(IndexerDeclaration);
        NS_AST_KIND(EventDeclaration);
        NS_AST_KIND(BaseConstructorInitializer);
        NS_AST_KIND(ThisConstructorInitializer);
        NS_AST_KIND(EnumDeclaration);
        NS_AST_KIND(EnumMemberDeclaration);
        NS_AST_KIND(ExternCDeclaration);
        NS_AST_KIND(BlockStatement);
        NS_AST_KIND(VariableDeclarationStatement);
        NS_AST_KIND(IfStatement);
        NS_AST_KIND(WhileStatement);
        NS_AST_KIND(DoWhileStatement);
        NS_AST_KIND(ForStatement);
        NS_AST_KIND(ForeachStatement);
        NS_AST_KIND(SwitchStatement);
        NS_AST_KIND(SwitchSection);
        NS_AST_KIND(SwitchLabel);
        NS_AST_KIND(BreakStatement);
        NS_AST_KIND(ContinueStatement);
        NS_AST_KIND(ReturnStatement);
        NS_AST_KIND(TryStatement);
        NS_AST_KIND(CatchClause);
        NS_AST_KIND(ThrowStatement);
        NS_AST_KIND(UsingStatement);
#undef NS_AST_KIND
    default:
        break;
    }

    return {};
}

std::string_view astNodeKindNamePart2(AstNodeKind kind) noexcept
{
    switch (kind)
    {
#define NS_AST_KIND(name)                                                                                              \
    case AstNodeKind::name:                                                                                            \
        return #name
        NS_AST_KIND(StaticAssertStatement);
        NS_AST_KIND(InlineAssemblyStatement);
        NS_AST_KIND(InlineAssemblyLine);
        NS_AST_KIND(InlineAssemblyInputOperand);
        NS_AST_KIND(InlineAssemblyOutputOperand);
        NS_AST_KIND(InlineAssemblyClobber);
        NS_AST_KIND(ExpressionStatement);
        NS_AST_KIND(IdentifierExpression);
        NS_AST_KIND(IntegerLiteralExpression);
        NS_AST_KIND(FloatingLiteralExpression);
        NS_AST_KIND(CharacterLiteralExpression);
        NS_AST_KIND(StringLiteralExpression);
        NS_AST_KIND(BooleanLiteralExpression);
        NS_AST_KIND(NullLiteralExpression);
        NS_AST_KIND(ThisExpression);
        NS_AST_KIND(BaseExpression);
        NS_AST_KIND(UnaryExpression);
        NS_AST_KIND(BinaryExpression);
        NS_AST_KIND(ConditionalExpression);
        NS_AST_KIND(AssignmentExpression);
        NS_AST_KIND(CallExpression);
        NS_AST_KIND(IndexExpression);
        NS_AST_KIND(MemberExpression);
        NS_AST_KIND(PointerMemberExpression);
        NS_AST_KIND(PostfixExpression);
        NS_AST_KIND(CastExpression);
        NS_AST_KIND(TypeTestExpression);
        NS_AST_KIND(SafeCastExpression);
        NS_AST_KIND(LambdaExpression);
        NS_AST_KIND(SizeofTypeExpression);
        NS_AST_KIND(SizeofExpression);
        NS_AST_KIND(AlignofTypeExpression);
        NS_AST_KIND(AlignofExpression);
        NS_AST_KIND(OffsetofExpression);
        NS_AST_KIND(DefaultValueExpression);
        NS_AST_KIND(NewExpression);
        NS_AST_KIND(ObjectCreationExpression);
        NS_AST_KIND(PlacementConstructionExpression);
        NS_AST_KIND(DeleteExpression);
        NS_AST_KIND(DestroyExpression);
#undef NS_AST_KIND
    default:
        break;
    }

    return {};
}

std::string_view astNodeKindNamePart3(AstNodeKind kind) noexcept
{
    switch (kind)
    {
#define NS_AST_KIND(name)                                                                                              \
    case AstNodeKind::name:                                                                                            \
        return #name
        NS_AST_KIND(StackallocExpression);
        NS_AST_KIND(MoveExpression);
        NS_AST_KIND(AggregateInitializerExpression);
        NS_AST_KIND(NullCoalescingExpression);
        NS_AST_KIND(NullConditionalMemberExpression);
        NS_AST_KIND(NullConditionalIndexExpression);
        NS_AST_KIND(CollectionExpression);
        NS_AST_KIND(RangeExpression);
        NS_AST_KIND(FromEndExpression);
        NS_AST_KIND(SpreadElementExpression);
        NS_AST_KIND(InterpolatedStringExpression);
        NS_AST_KIND(WithExpression);
        NS_AST_KIND(TupleExpression);
        NS_AST_KIND(DeconstructionDeclarationStatement);
        NS_AST_KIND(AssociatedTypeDeclaration);
        NS_AST_KIND(AssociatedConstantDeclaration);
        NS_AST_KIND(ExtensionDeclaration);
        NS_AST_KIND(ResultPropagationExpression);
        NS_AST_KIND(MatchExpression);
        NS_AST_KIND(MatchArmExpression);
        NS_AST_KIND(MatchValueExpression);
        NS_AST_KIND(LoopExpression);
        NS_AST_KIND(AwaitExpression);
        NS_AST_KIND(YieldReturnStatement);
        NS_AST_KIND(YieldBreakStatement);
        NS_AST_KIND(SuspendStatement);
        NS_AST_KIND(NameOfExpression);
        NS_AST_KIND(OverflowPolicyExpression);
        NS_AST_KIND(TypeArgumentExpression);
        NS_AST_KIND(VariableTemplateExpression);
        NS_AST_KIND(StaticFieldIterationStatement);
#undef NS_AST_KIND
    default:
        break;
    }

    return {};
}

} // namespace

std::string_view astNodeKindName(AstNodeKind kind) noexcept
{
    const std::string_view part1 = astNodeKindNamePart1(kind);
    if (!part1.empty())
    {
        return part1;
    }

    const std::string_view part2 = astNodeKindNamePart2(kind);
    if (!part2.empty())
    {
        return part2;
    }

    const std::string_view part3 = astNodeKindNamePart3(kind);
    if (!part3.empty())
    {
        return part3;
    }

    return "UnknownAstNode";
}
} // namespace nativesharp::ast
