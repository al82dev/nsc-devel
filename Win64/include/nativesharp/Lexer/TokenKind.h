#pragma once

#include <string_view>

namespace nativesharp::lexer
{
enum class TokenKind
{
    EndOfFile,
    Invalid,
    Identifier,
    IntegerLiteral,
    FloatingLiteral,
    CharacterLiteral,
    StringLiteral,
    // Raw physical-line records emitted only between the outer braces of contextual `asm {}`.
    // Their lexemes retain source bytes exactly; parsing and validation happen in later layers.
    AssemblyText,
    AssemblyNewLine,

    KwVoid,
    KwBool,
    // ID 89. `sbyte` va DENTRO del rango KwVoid..KwString, y el sitio no es cosmetico:
    // `isBuiltinTypeKeyword` es una COMPARACION DE RANGO (`kind >= KwVoid && kind <= KwString`),
    // no una lista. Un enumerador de tipo colocado fuera de ese rango compila sin una queja y
    // luego no se reconoce como tipo en ninguna de las ocho llamadas del parser; uno colocado
    // dentro por accidente convertiria en tipo a lo que no lo es. Aqui, entre `byte` y `char`,
    // queda con su familia y dentro del rango.
    KwSByte,
    KwByte,
    KwChar,
    KwShort,
    KwUShort,
    KwInt,
    KwUInt,
    KwLong,
    KwULong,
    KwNInt,
    KwNUInt,
    KwInt128,
    KwUInt128,
    KwFloat,
    KwDouble,
    KwString,
    KwConst,
    KwStatic,
    KwReadonly,
    KwVolatile,
    KwInline,
    KwForceInline,
    KwNoInline,
    // NativeSharp item 321. Declares a callable whose body cannot allocate from the heap.
    KwNoHeap,
    KwPublic,
    KwInternal,
    KwProtected,
    KwPrivate,
    KwIf,
    KwElse,
    KwWhile,
    KwDo,
    KwFor,
    // `switch` / `case`. `default` already existed -- it is also the keyword for the default
    // value of a type -- so the switch grammar reuses KwDefault rather than adding a second
    // spelling of the same word.
    KwSwitch,
    KwCase,
    KwBreak,
    KwContinue,
    KwReturn,
    KwTry,
    KwCatch,
    KwFinally,
    KwThrow,
    KwStruct,
    KwClass,
    KwInterface,
    KwEnum,
    KwNamespace,
    KwUsing,
    KwNew,
    KwDelete,
    // NativeSharp item 319. Ends an object's lifetime without releasing its storage.
    KwDestroy,
    KwStackalloc,
    KwSizeof,
    KwAlignof,
    KwOffsetof,
    KwStaticAssert,
    KwDefault,
    KwExtern,
    KwExport,
    KwC,
    // NativeSharp item 344. Microsoft x64 vector calling convention.
    KwVectorCall,
    KwTrue,
    KwFalse,
    KwNull,
    KwThis,
    KwBase,
    KwVirtual,
    KwOverride,
    KwAbstract,
    KwSealed,
    KwGet,
    KwSet,
    KwOperator,
    KwImplicit,
    KwExplicit,
    KwIs,
    KwAs,
    KwDelegate,
    KwEvent,
    KwRaii,
    KwMove,
    KwOwned,
    KwBorrowed,
    KwVar,
    KwForeach,
    KwIn,

    LeftParen,
    RightParen,
    LeftBrace,
    RightBrace,
    LeftBracket,
    RightBracket,
    Semicolon,
    Comma,
    Colon,
    // Conditional expression `c ? a : b`. The only place `?` appears in the grammar.
    Question,
    Dot,
    Ellipsis,
    Arrow,
    FatArrow,

    Plus,
    Minus,
    Star,
    Slash,
    Percent,
    PlusPlus,
    MinusMinus,
    EqualEqual,
    BangEqual,
    Less,
    LessEqual,
    Greater,
    GreaterEqual,
    Bang,
    AmpAmp,
    PipePipe,
    Amp,
    Pipe,
    Caret,
    Tilde,
    LessLess,
    GreaterGreater,
    Equal,
    PlusEqual,
    MinusEqual,
    StarEqual,
    SlashEqual,
    PercentEqual,
    AmpEqual,
    PipeEqual,
    CaretEqual,
    LessLessEqual,
    GreaterGreaterEqual,

    // NativeSharp T01 tokens are appended so the numeric identity of every 2.x token stays
    // stable for serialized diagnostics and syntax caches.
    InterpolatedStringLiteral,
    QuestionQuestion,
    QuestionQuestionEqual,
    QuestionDot,
    // NS304-T10-F05: null-conditional index `?[` (READ/WRITE residual).
    QuestionBracket,
    DotDot,
    // NativeSharp T09-F02. Inclusive lazy-range delimiter. Appended to
    // preserve every serialized token identity from earlier compiler lines.
    DotDotEqual,
    // NS304-T10-F01: `u8"..."` — a typed UTF-8 literal (ReadOnlySpan<byte>), not the `byte` keyword.
    // Appended to preserve every previously serialized token identity.
    Utf8StringLiteral
};

std::string_view tokenKindName(TokenKind kind) noexcept;
bool isBuiltinTypeKeyword(TokenKind kind) noexcept;
bool isOwnershipQualifierKeyword(TokenKind kind) noexcept;
bool isAssignmentOperator(TokenKind kind) noexcept;
// IDs 79/81: el operador BASE de una asignacion compuesta (`+=` -> `+`). Invalid si no lo es.
TokenKind compoundAssignmentBaseOperator(TokenKind kind) noexcept;
} // namespace nativesharp::lexer
