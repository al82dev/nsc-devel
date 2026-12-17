#pragma once

#include <string_view>

namespace nativesharp::ast
{
enum class AstNodeKind
{
    CompilationUnit,
    NamespaceDeclaration,
    UsingNamespaceDirective,
    UsingAliasDirective,
    FunctionDeclaration,
    ParameterDeclaration,
    GlobalVariableDeclaration,
    StructDeclaration,
    ClassDeclaration,
    InterfaceDeclaration,
    DelegateDeclaration,
    FieldDeclaration,
    MethodDeclaration,
    ConstructorDeclaration,
    DestructorDeclaration,
    PropertyDeclaration,
    IndexerDeclaration,
    EventDeclaration,
    BaseConstructorInitializer,
    ThisConstructorInitializer,
    EnumDeclaration,
    EnumMemberDeclaration,
    ExternCDeclaration,

    BlockStatement,
    VariableDeclarationStatement,
    IfStatement,
    WhileStatement,
    DoWhileStatement,
    ForStatement,
    ForeachStatement,
    // `switch (governing) { case a: case b: ...; default: ...; }`
    //
    // SwitchStatement: first() is the governing expression; children() are the sections in
    // source order.
    // SwitchSection:   children() are the labels first, then the statements. A label is a
    //                  SwitchLabel node; the statements are anything parseStatement produces.
    //                  The split point is stored so the two runs never have to be
    //                  distinguished by kind.
    // SwitchLabel:     first() is the constant expression, or nullptr for `default`.
    //                  flag() is true for `default`.
    //
    // There is NO fall-through: a section that finishes leaves the switch. See doc 72.
    SwitchStatement,
    SwitchSection,
    SwitchLabel,
    BreakStatement,
    ContinueStatement,
    ReturnStatement,
    TryStatement,
    CatchClause,
    ThrowStatement,
    UsingStatement,
    StaticAssertStatement,
    // `asm { ... }`. Item 287 records the structural assembly block and its canonical token
    // spelling. Assembly-specific tokens and per-instruction locations are introduced by item
    // 288; operands and executable semantics are deliberately later layers.
    InlineAssemblyStatement,
    // One non-blank physical line inside InlineAssemblyStatement. text() is the exact
    // non-whitespace spelling and range() begins at its first significant source byte.
    InlineAssemblyLine,
    // A positional `in(expression : "constraint")` operand. first() is the NativeSharp
    // expression, integerValue() is its zero-based input ordinal, auxiliaryText() is the
    // normalized operand constraint, and flag() records whether it was written explicitly.
    InlineAssemblyInputOperand,
    // A positional `out(target : "constraint")` operand. first() is a writable NativeSharp
    // lvalue, integerValue() is its zero-based `$outN` ordinal, auxiliaryText() is the normalized
    // operand constraint, and flag() records whether it was written explicitly.
    InlineAssemblyOutputOperand,
    // One canonical name from `clobber("name", ...)`. text() is lowercase, integerValue() is the
    // stable source ordinal, auxiliaryText() classifies it as register, flags, or memory, and
    // flag() marks a Windows x64 nonvolatile register that the backend must preserve.
    InlineAssemblyClobber,
    ExpressionStatement,

    IdentifierExpression,
    IntegerLiteralExpression,
    FloatingLiteralExpression,
    CharacterLiteralExpression,
    StringLiteralExpression,
    BooleanLiteralExpression,
    NullLiteralExpression,
    ThisExpression,
    BaseExpression,
    UnaryExpression,
    BinaryExpression,
    // `condition ? whenTrue : whenFalse`. first() is the condition, second() the true
    // branch, third() the false branch. Both branches are lazily evaluated, like `&&`.
    ConditionalExpression,
    AssignmentExpression,
    CallExpression,
    IndexExpression,
    MemberExpression,
    PointerMemberExpression,
    PostfixExpression,
    CastExpression,
    TypeTestExpression,
    SafeCastExpression,
    LambdaExpression,
    SizeofTypeExpression,
    SizeofExpression,
    AlignofTypeExpression,
    AlignofExpression,
    OffsetofExpression,
    DefaultValueExpression,
    NewExpression,
    ObjectCreationExpression,
    // Item 317. `new (storage) T(args)` names storage separately from constructor arguments.
    // Physical construction into that address is introduced by item 318.
    PlacementConstructionExpression,
    DeleteExpression,
    // Item 319. `destroy operand` runs object destruction but preserves the backing bytes.
    DestroyExpression,
    StackallocExpression,
    MoveExpression,
    // C7 "aggregate initializer": `V v = {1, 2};` -- the braced form, with the elements as
    // children in declaration order and nested braces for nested aggregates.
    AggregateInitializerExpression,

    // NativeSharp T01. Appended to preserve existing serialized node identities.
    NullCoalescingExpression,
    NullConditionalMemberExpression,
    // NS304-T10-F05: null-conditional index `obj?[i]` (READ/WRITE residual).
    NullConditionalIndexExpression,
    // NS304-T09-F05: collection expression `[a, b, c]` (C# 12). Elementos en children().
    CollectionExpression,
    RangeExpression,
    FromEndExpression,
    SpreadElementExpression,
    InterpolatedStringExpression,
    WithExpression,

    // NativeSharp T02. A tuple remains a structural aggregate; assignment decides whether
    // this syntax is a value literal or a deconstruction target.
    TupleExpression,
    // NativeSharp T02-F03. `var (a, _, b) = tuple;`: first() is the source expression and
    // children are identifier bindings/discards in textual order.
    DeconstructionDeclarationStatement,
    // NativeSharp T05-F03. Logical trait items: neither node introduces object storage nor a
    // callable ABI entry. typeSyntax() is the optional/default associated type; for a constant it
    // is the declared value type and first() is the optional/default constant expression.
    AssociatedTypeDeclaration,
    AssociatedConstantDeclaration,
    // NativeSharp T05-F06. Container only: productive extension members are lowered by the
    // parser to ordinary namespace functions with a synthetic receiver parameter.
    ExtensionDeclaration,

    // NativeSharp T07-F01. `result?` consumes one compatible Result variant. first() is the
    // carrier expression. The semantic binding freezes both variant contracts, the optional
    // explicit error adapter, and the cleanup path used by the conditional early return.
    // Appended so every previously serialized node identity remains stable.
    ResultPropagationExpression,

    // NativeSharp T03-F03. MatchExpression evaluates first() exactly once and owns ordered
    // MatchArmExpression children. An arm stores its structural condition in first(), optional
    // guard in second(), result in third(), and generated binding declarations in children().
    // MatchValueExpression is the compiler-owned reference to the single governing value.
    MatchExpression,
    MatchArmExpression,
    MatchValueExpression,
    // NativeSharp T07-F05. `loop [label] { ... }` is a value expression. first() is the
    // body block and text() is the optional label. BreakStatement::first() carries an optional
    // result value; BreakStatement/ContinueStatement::text() carries an optional target label.
    LoopExpression,
    // NativeSharp T05-F01. `await expr` is a first-class expression until the productive
    // state-machine lowering (T05-F03) materializes it. first() is the awaited operand.
    AwaitExpression,
    // NativeSharp T06-F01. `yield return expr` / `yield break`. first() is the yielded value
    // (nullptr for break). The productive frame lowering is T06-F03.
    YieldReturnStatement,
    YieldBreakStatement,
    // NativeSharp T05-F09. A bare `yield;` in an async body is an explicit suspension point:
    // the poll suspends once (state = resume index) and continues on the next poll. No value.
    SuspendStatement,

    // NativeSharp T10-F07. first() preserves the source operand; typeSyntaxes() preserves
    // explicit generic arguments. Semantic analysis resolves that syntax without evaluating it
    // before the node becomes a compile-time string constant.
    NameOfExpression,
    // NS304-T15-F05. `checked(expr)` / `saturating(expr)`. first() is the wrapped expression and
    // auxiliaryText() is the policy spelling ("checked" or "saturating").
    OverflowPolicyExpression,
    // Compile-time field iteration. typeSyntax() selects the type, text() is
    // the descriptor name, and first() retains the unexpanded source body.
    StaticFieldIterationStatement,
    // EN: T19-042. A predefined type written as a call argument (`SIZE(int)`, `CAST(x, long*)`); typeSyntax() is the
    //     type. Only a C function-like macro accepts it: it passes the C spelling of the type.
    // ES: T19-042. Un tipo predefinido escrito como argumento de llamada (`SIZE(int)`, `CAST(x, long*)`); typeSyntax()
    //     es el tipo. Solo una macro de funcion C lo acepta: pasa la escritura C del tipo.
    TypeArgumentExpression,
    // EN: X4-04. A C++ variable template specialization written as a value (`lib.sz<long>`): first() is the name and
    //     typeSyntaxes() the arguments. Clang evaluates it before name binding and a literal replaces it.
    // ES: X4-04. Una especializacion de plantilla de variable C++ escrita como valor (`lib.sz<long>`): first() es el
    //     nombre y typeSyntaxes() los argumentos. Clang la evalua antes de enlazar nombres y un literal la reemplaza.
    VariableTemplateExpression
};

std::string_view astNodeKindName(AstNodeKind kind) noexcept;
} // namespace nativesharp::ast
