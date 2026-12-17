#include "nativesharp/Diagnostics/DiagnosticEngine.h"
#include "nativesharp/Lexer/Lexer.h"
#include "nativesharp/Lexer/TokenKind.h"
#include "nativesharp/Source/SourceManager.h"

#include "../support/TestContext.h"

#include <cstdint>
#include <string>
#include <vector>

namespace
{
std::vector<nativesharp::lexer::Token> lex(std::string sourceText,
                                           nativesharp::diagnostics::DiagnosticEngine& diagnostics,
                                           nativesharp::source::SourceManager& sources)
{
    const nativesharp::FileId id = sources.addBuffer("lexer.ns", std::move(sourceText));
    const nativesharp::source::SourceFile* file = sources.getFile(id);
    nativesharp::lexer::Lexer lexer(*file, diagnostics);
    return lexer.lexAll();
}
} // namespace

int main()
{
    using namespace nativesharp;
    using namespace nativesharp::lexer;
    using nativesharp::tests::TestContext;

    TestContext tests;

    {
        diagnostics::DiagnosticEngine diagnostics;
        source::SourceManager sources;
        const std::string sourceText = "\xEF\xBB\xBFint Main() { // line\n"
                                       "  /* block */ uint x = 0xFFu; long y = 0b1010L;\n"
                                       "  float f = 2f; double d = 1.25e+2; char c = '\\x41';\n"
                                       "  char* s = \"A\\nB\"; x <<= 1; return x >= 1 && true || false; }";
        const std::vector<Token> tokens = lex(sourceText, diagnostics, sources);
        tests.expect(!diagnostics.hasErrors(), "valid lexical corpus has no diagnostics");
        tests.expect(!tokens.empty() && tokens.front().kind() == TokenKind::KwInt, "UTF-8 BOM is skipped");
        tests.expect(tokens.back().kind() == TokenKind::EndOfFile, "lexer always emits EOF");

        bool sawHex = false;
        bool sawBinary = false;
        bool sawFloat = false;
        bool sawString = false;
        bool sawShiftAssign = false;
        bool sawLogicalOr = false;
        for (const Token& token : tokens)
        {
            if (token.kind() == TokenKind::IntegerLiteral && token.lexeme() == "0xFFu")
            {
                sawHex = true;
            }
            if (token.kind() == TokenKind::IntegerLiteral && token.lexeme() == "0b1010L")
            {
                sawBinary = true;
            }
            if (token.kind() == TokenKind::FloatingLiteral && token.lexeme() == "2f")
            {
                sawFloat = true;
            }
            if (token.kind() == TokenKind::StringLiteral)
            {
                sawString = true;
            }
            if (token.kind() == TokenKind::LessLessEqual)
            {
                sawShiftAssign = true;
            }
            if (token.kind() == TokenKind::PipePipe)
            {
                sawLogicalOr = true;
            }
        }
        tests.expect(sawHex, "hexadecimal integer literal is one token");
        tests.expect(sawBinary, "binary integer literal is one token");
        tests.expect(sawFloat, "digits plus f suffix forms floating literal");
        tests.expect(sawString, "string literal is recognized");
        tests.expect(sawShiftAssign, "maximal munch recognizes <<=");
        tests.expect(sawLogicalOr, "maximal munch recognizes ||");
    }

    {
        diagnostics::DiagnosticEngine diagnostics;
        source::SourceManager sources;
        const std::vector<Token> tokens = lex("1.X 1.0f ++ -- -> >>=", diagnostics, sources);
        tests.expect(!diagnostics.hasErrors(), "operator maximal-munch sample is valid");
        tests.expect(tokens.size() == 9, "operator sample produces expected token stream length");
        tests.expect(tokens[0].kind() == TokenKind::IntegerLiteral, "1.X begins with integer literal");
        tests.expect(tokens[1].kind() == TokenKind::Dot, "1.X keeps dot separate");
        tests.expect(tokens[2].kind() == TokenKind::Identifier, "1.X ends with identifier");
        tests.expect(tokens[3].kind() == TokenKind::FloatingLiteral, "1.0f is one floating token");
        tests.expect(tokens[4].kind() == TokenKind::PlusPlus, "++ is one token");
        tests.expect(tokens[5].kind() == TokenKind::MinusMinus, "-- is one token");
        tests.expect(tokens[6].kind() == TokenKind::Arrow, "-> is one token");
        tests.expect(tokens[7].kind() == TokenKind::GreaterGreaterEqual, ">>= is one token");
    }

    {
        diagnostics::DiagnosticEngine diagnostics;
        source::SourceManager sources;
        const std::vector<Token> tokens = lex("'A' '\\n' '\\xFF' \"x\\t\\x41\"", diagnostics, sources);
        tests.expect(!diagnostics.hasErrors(), "valid character and string escapes lex successfully");
        tests.expect(tokens[0].kind() == TokenKind::CharacterLiteral, "character literal token kind");
        tests.expect(std::get<std::uint8_t>(tokens[0].value()) == 65, "character literal payload is decoded");
        tests.expect(std::get<std::uint8_t>(tokens[1].value()) == 10, "simple escape payload is decoded");
        tests.expect(std::get<std::uint8_t>(tokens[2].value()) == 255, "hex escape payload is decoded");
        tests.expect(std::get<std::string>(tokens[3].value()) == std::string("x\tA"),
                     "string escape payload is decoded");
    }

    {
        diagnostics::DiagnosticEngine diagnostics;
        source::SourceManager sources;
        (void)lex("/* unterminated", diagnostics, sources);
        tests.expect(diagnostics.hasErrors(), "unterminated block comment is diagnosed");
        tests.expect(diagnostics.diagnostics().front().id() == diagnostics::DiagnosticId::UnterminatedBlockComment,
                     "unterminated block comment uses dedicated diagnostic");
    }

    {
        diagnostics::DiagnosticEngine diagnostics;
        source::SourceManager sources;
        (void)lex("\"bad\\q\" @", diagnostics, sources);
        tests.expect(diagnostics.errorCount() >= 2, "invalid escape and unexpected character are both diagnosed");
    }

    {
        diagnostics::DiagnosticEngine diagnostics;
        source::SourceManager sources;
        (void)lex("0x 0b 1e+ 42uuu", diagnostics, sources);
        tests.expect(diagnostics.errorCount() == 4, "four malformed numeric literals produce four diagnostics");
        bool allNumeric = true;
        for (const diagnostics::Diagnostic& diagnostic : diagnostics.diagnostics())
        {
            allNumeric = allNumeric && diagnostic.id() == diagnostics::DiagnosticId::InvalidNumericLiteral;
        }
        tests.expect(allNumeric, "malformed numeric literals use InvalidNumericLiteral diagnostic IDs");
    }

    {
        diagnostics::DiagnosticEngine diagnostics;
        source::SourceManager sources;
        const std::vector<Token> tokens = lex("if If extern C c class partial", diagnostics, sources);
        tests.expect(!diagnostics.hasErrors(), "case-sensitivity keyword sample lexes without errors");
        tests.expect(tokens[0].kind() == TokenKind::KwIf, "lowercase if is a keyword");
        tests.expect(tokens[1].kind() == TokenKind::Identifier,
                     "If is an identifier because keywords are case-sensitive");
        tests.expect(tokens[2].kind() == TokenKind::KwExtern && tokens[3].kind() == TokenKind::Identifier &&
                         tokens[3].lexeme() == "C",
                     "C remains an identifier for contextual extern C parsing");
        tests.expect(tokens[4].kind() == TokenKind::Identifier, "lowercase c is not the C linkage keyword");
        tests.expect(tokens[5].kind() == TokenKind::KwClass, "class remains a reserved type keyword");
        tests.expect(tokens[6].kind() == TokenKind::Identifier,
                     "partial remains lexical Identifier because it is a contextual keyword");
    }

    {
        diagnostics::DiagnosticEngine diagnostics;
        source::SourceManager sources;
        const std::string allKeywords = "void bool byte char short ushort int uint long ulong nint nuint float double "
                                        "const public internal protected private "
                                        "if else while for break continue return struct class enum namespace using new "
                                        "delete destroy stackalloc sizeof alignof offsetof static_assert "
                                        "extern true false null this";
        const std::vector<Token> tokens = lex(allKeywords, diagnostics, sources);
        const std::vector<TokenKind> expected = {
            TokenKind::KwVoid,     TokenKind::KwBool,      TokenKind::KwByte,         TokenKind::KwChar,
            TokenKind::KwShort,    TokenKind::KwUShort,    TokenKind::KwInt,          TokenKind::KwUInt,
            TokenKind::KwLong,     TokenKind::KwULong,     TokenKind::KwNInt,         TokenKind::KwNUInt,
            TokenKind::KwFloat,    TokenKind::KwDouble,    TokenKind::KwConst,        TokenKind::KwPublic,
            TokenKind::KwInternal, TokenKind::KwProtected, TokenKind::KwPrivate,      TokenKind::KwIf,
            TokenKind::KwElse,     TokenKind::KwWhile,     TokenKind::KwFor,          TokenKind::KwBreak,
            TokenKind::KwContinue, TokenKind::KwReturn,    TokenKind::KwStruct,       TokenKind::KwClass,
            TokenKind::KwEnum,     TokenKind::KwNamespace, TokenKind::KwUsing,        TokenKind::KwNew,
            TokenKind::KwDelete,   TokenKind::KwDestroy,   TokenKind::KwStackalloc,   TokenKind::KwSizeof,
            TokenKind::KwAlignof,  TokenKind::KwOffsetof,  TokenKind::KwStaticAssert, TokenKind::KwExtern,
            TokenKind::KwTrue,     TokenKind::KwFalse,     TokenKind::KwNull,         TokenKind::KwThis,
            TokenKind::EndOfFile};
        bool matches = tokens.size() == expected.size();
        for (std::size_t index = 0; matches && index < expected.size(); ++index)
        {
            matches = tokens[index].kind() == expected[index];
        }
        tests.expect(!diagnostics.hasErrors() && matches,
                     "complete Stage 26 reserved-keyword set maps to exact token kinds");
    }

    {
        diagnostics::DiagnosticEngine diagnostics;
        source::SourceManager sources;
        const std::string punctuationAndOperators =
            "( ) { } [ ] ; , . -> + - * / % ++ -- == != < <= > >= ! && || & | ^ ~ << >> "
            "= += -= *= /= %= &= |= ^= <<= >>=";
        const std::vector<Token> tokens = lex(punctuationAndOperators, diagnostics, sources);
        const std::vector<TokenKind> expected = {TokenKind::LeftParen,
                                                 TokenKind::RightParen,
                                                 TokenKind::LeftBrace,
                                                 TokenKind::RightBrace,
                                                 TokenKind::LeftBracket,
                                                 TokenKind::RightBracket,
                                                 TokenKind::Semicolon,
                                                 TokenKind::Comma,
                                                 TokenKind::Dot,
                                                 TokenKind::Arrow,
                                                 TokenKind::Plus,
                                                 TokenKind::Minus,
                                                 TokenKind::Star,
                                                 TokenKind::Slash,
                                                 TokenKind::Percent,
                                                 TokenKind::PlusPlus,
                                                 TokenKind::MinusMinus,
                                                 TokenKind::EqualEqual,
                                                 TokenKind::BangEqual,
                                                 TokenKind::Less,
                                                 TokenKind::LessEqual,
                                                 TokenKind::Greater,
                                                 TokenKind::GreaterEqual,
                                                 TokenKind::Bang,
                                                 TokenKind::AmpAmp,
                                                 TokenKind::PipePipe,
                                                 TokenKind::Amp,
                                                 TokenKind::Pipe,
                                                 TokenKind::Caret,
                                                 TokenKind::Tilde,
                                                 TokenKind::LessLess,
                                                 TokenKind::GreaterGreater,
                                                 TokenKind::Equal,
                                                 TokenKind::PlusEqual,
                                                 TokenKind::MinusEqual,
                                                 TokenKind::StarEqual,
                                                 TokenKind::SlashEqual,
                                                 TokenKind::PercentEqual,
                                                 TokenKind::AmpEqual,
                                                 TokenKind::PipeEqual,
                                                 TokenKind::CaretEqual,
                                                 TokenKind::LessLessEqual,
                                                 TokenKind::GreaterGreaterEqual,
                                                 TokenKind::EndOfFile};
        bool matches = tokens.size() == expected.size();
        for (std::size_t index = 0; matches && index < expected.size(); ++index)
        {
            matches = tokens[index].kind() == expected[index];
        }
        tests.expect(!diagnostics.hasErrors() && matches,
                     "the complete NativeSharp punctuation/operator set maps to exact token kinds");
    }

    {
        diagnostics::DiagnosticEngine ordinaryDiagnostics;
        source::SourceManager ordinarySources;
        const auto ordinary = lex("$\"x}\"", ordinaryDiagnostics, ordinarySources);
        tests.expect(ordinary[0].kind() == TokenKind::Invalid && ordinaryDiagnostics.diagnostics().size() == 1 &&
                         ordinaryDiagnostics.diagnostics()[0].message() ==
                             "interpolated string literal contains an unmatched closing brace",
                     "interpolation reports an unmatched closing brace locally");
        diagnostics::DiagnosticEngine unmatchedDiagnostics;
        source::SourceManager unmatchedSources;
        const auto unmatched = lex("$\"\"\"x}\"\"\"", unmatchedDiagnostics, unmatchedSources);
        tests.expect(unmatched[0].kind() == TokenKind::Invalid && unmatchedDiagnostics.diagnostics().size() == 1 &&
                         unmatchedDiagnostics.diagnostics()[0].message() ==
                             "raw interpolated string literal contains an unmatched closing brace",
                     "raw interpolation reports an unmatched closing brace accurately");
        diagnostics::DiagnosticEngine controlDiagnostics;
        source::SourceManager controlSources;
        const auto control = lex(std::string("$\"\"\"") + '\x01' + "\"\"\"", controlDiagnostics, controlSources);
        tests.expect(control[0].kind() == TokenKind::Invalid && controlDiagnostics.diagnostics().size() == 1 &&
                         controlDiagnostics.diagnostics()[0].message() ==
                             "raw interpolated string literal contains an invalid control byte",
                     "raw interpolation preserves the control-byte diagnostic");
        diagnostics::DiagnosticEngine escapedDiagnostics;
        source::SourceManager escapedSources;
        const auto escaped = lex("$\"\"\"x}}\"\"\"", escapedDiagnostics, escapedSources);
        tests.expect(escaped[0].kind() == TokenKind::InterpolatedStringLiteral &&
                         escapedDiagnostics.diagnostics().empty(),
                     "raw interpolation accepts an escaped closing brace");
    }
    {
        for (const std::string& malformed :
             {std::string("u8\"") + char(0xc0) + char(0x80) + "\"",
              std::string("u8\"\"\"") + char(0xc0) + char(0x80) + "\"\"\"", std::string("u8\"unterminated"),
              std::string("u8\"\"\"unterminated"), std::string("u8\"bad\\q\"")})
        {
            diagnostics::DiagnosticEngine diagnostics;
            source::SourceManager sources;
            const auto tokens = lex(malformed, diagnostics, sources);
            tests.expect(tokens[0].kind() == TokenKind::Invalid && diagnostics.hasErrors(),
                         "malformed UTF-8 typed literals retain Invalid and report an error");
        }
        diagnostics::DiagnosticEngine diagnostics;
        source::SourceManager sources;
        const auto tokens = lex("u8\"valid\"", diagnostics, sources);
        tests.expect(tokens[0].kind() == TokenKind::Utf8StringLiteral && !diagnostics.hasErrors(),
                     "valid UTF-8 typed literals retain their token kind");
    }
    {
        const std::string invalidUtf8 = std::string(1, char(0xc0)) + char(0x80);
        for (const std::string& source : {std::string("$\"") + invalidUtf8 + "\"", std::string("$\"") + char(1) + "\"",
                                          std::string("$\"\"\"") + invalidUtf8 + "\"\"\""})
        {
            diagnostics::DiagnosticEngine diagnostics;
            source::SourceManager sources;
            const auto tokens = lex(source, diagnostics, sources);
            tests.expect(tokens[0].kind() == TokenKind::Invalid && diagnostics.hasErrors(),
                         "invalid bytes in interpolated literal segments are diagnosed");
        }
        diagnostics::DiagnosticEngine validDiagnostics;
        source::SourceManager validSources;
        const auto valid =
            lex(std::string("$\"") + char(0xc3) + char(0xa9) + "\\t{value}\"", validDiagnostics, validSources);
        tests.expect(valid[0].kind() == TokenKind::InterpolatedStringLiteral && !validDiagnostics.hasErrors(),
                     "valid UTF-8, escapes and expression holes remain accepted");
        diagnostics::DiagnosticEngine rawDiagnostics;
        source::SourceManager rawSources;
        const auto raw = lex(std::string("$\"\"\"") + char(0xc3) + char(0xa9) + "\t\"\"\"", rawDiagnostics, rawSources);
        tests.expect(raw[0].kind() == TokenKind::InterpolatedStringLiteral && !rawDiagnostics.hasErrors(),
                     "raw interpolation accepts valid UTF-8 and raw tab");
        diagnostics::DiagnosticEngine holeDiagnostics;
        source::SourceManager holeSources;
        const auto hole = lex(std::string("$\"{") + invalidUtf8 + "}\"", holeDiagnostics, holeSources);
        tests.expect(hole[0].kind() == TokenKind::InterpolatedStringLiteral && !holeDiagnostics.hasErrors(),
                     "interpolation leaves expression-hole bytes for the expression lexer");
        diagnostics::DiagnosticEngine rawHoleDiagnostics;
        source::SourceManager rawHoleSources;
        const auto rawHole = lex(std::string("$\"\"\"{") + invalidUtf8 + "}\"\"\"", rawHoleDiagnostics, rawHoleSources);
        tests.expect(rawHole[0].kind() == TokenKind::InterpolatedStringLiteral && !rawHoleDiagnostics.hasErrors(),
                     "raw interpolation leaves expression-hole UTF-8 validation to the expression lexer");
        std::string holeBytes = invalidUtf8;
        holeBytes.push_back(char(0));
        holeBytes.push_back(char(0x1f));
        holeBytes.push_back(char(0xf5));
        diagnostics::DiagnosticEngine preservedDiagnostics;
        source::SourceManager preservedSources;
        const auto preserved = lex(std::string("$\"{") + holeBytes + "}\"", preservedDiagnostics, preservedSources);
        tests.expect(preserved[0].kind() == TokenKind::InterpolatedStringLiteral && !preservedDiagnostics.hasErrors() &&
                         std::get<std::string>(preserved[0].value()) == "{" + holeBytes + "}",
                     "interpolation preserves every expression-hole byte for later lexing");
    }
    {
        for (const std::string& source :
             {std::string("$\"{outer{inner}}\""), std::string("$\"\"\"{outer{inner}}\"\"\"")})
        {
            diagnostics::DiagnosticEngine diagnostics;
            source::SourceManager sources;
            const auto tokens = lex(source, diagnostics, sources);
            tests.expect(tokens[0].kind() == TokenKind::InterpolatedStringLiteral && !diagnostics.hasErrors() &&
                             std::get<std::string>(tokens[0].value()) == "{outer{inner}}",
                         "nested braces inside interpolation holes remain intact");
        }
    }
    return tests.result();
}
