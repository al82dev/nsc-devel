#include "nativesharp/Lexer/Lexer.h"

#include "nativesharp/Diagnostics/DiagnosticId.h"
#include "nativesharp/Diagnostics/DiagnosticSeverity.h"
#include "nativesharp/Lexer/Keyword.h"

#include <algorithm>
#include <array>
#include <charconv>
#include <cctype>
#include <cstdlib>
#include <string_view>

namespace nativesharp::lexer
{
namespace
{
bool isIdentifierStart(char value) noexcept
{
    return (value >= 'A' && value <= 'Z') || (value >= 'a' && value <= 'z') || value == '_';
}

bool isIdentifierPart(char value) noexcept
{
    return isIdentifierStart(value) || (value >= '0' && value <= '9');
}

bool isDecimalDigit(char value) noexcept
{
    return value >= '0' && value <= '9';
}

bool isHexDigit(char value) noexcept
{
    return isDecimalDigit(value) || (value >= 'A' && value <= 'F') || (value >= 'a' && value <= 'f');
}

int hexValue(char value) noexcept
{
    if (value >= '0' && value <= '9')
    {
        return value - '0';
    }

    if (value >= 'A' && value <= 'F')
    {
        return 10 + value - 'A';
    }

    return 10 + value - 'a';
}
} // namespace

namespace
{
struct KeywordEntry final
{
    std::string_view text;
    TokenKind kind = TokenKind::Identifier;
};

constexpr std::array<KeywordEntry, 97> keywords{{
    {"abstract", TokenKind::KwAbstract},
    {"alignof", TokenKind::KwAlignof},
    {"as", TokenKind::KwAs},
    {"base", TokenKind::KwBase},
    {"bool", TokenKind::KwBool},
    {"borrowed", TokenKind::KwBorrowed},
    {"break", TokenKind::KwBreak},
    {"byte", TokenKind::KwByte},
    {"case", TokenKind::KwCase},
    {"catch", TokenKind::KwCatch},
    {"char", TokenKind::KwChar},
    {"class", TokenKind::KwClass},
    {"const", TokenKind::KwConst},
    {"continue", TokenKind::KwContinue},
    {"default", TokenKind::KwDefault},
    {"delegate", TokenKind::KwDelegate},
    {"delete", TokenKind::KwDelete},
    {"destroy", TokenKind::KwDestroy},
    {"do", TokenKind::KwDo},
    {"double", TokenKind::KwDouble},
    {"else", TokenKind::KwElse},
    {"enum", TokenKind::KwEnum},
    {"event", TokenKind::KwEvent},
    {"explicit", TokenKind::KwExplicit},
    {"export", TokenKind::KwExport},
    {"extern", TokenKind::KwExtern},
    {"false", TokenKind::KwFalse},
    {"finally", TokenKind::KwFinally},
    {"float", TokenKind::KwFloat},
    {"for", TokenKind::KwFor},
    {"forceinline", TokenKind::KwForceInline},
    {"foreach", TokenKind::KwForeach},
    {"get", TokenKind::KwGet},
    {"i128", TokenKind::KwInt128},
    {"i16", TokenKind::KwShort},
    {"i32", TokenKind::KwInt},
    {"i64", TokenKind::KwLong},
    {"i8", TokenKind::KwSByte},
    {"if", TokenKind::KwIf},
    {"implicit", TokenKind::KwImplicit},
    {"in", TokenKind::KwIn},
    {"inline", TokenKind::KwInline},
    {"int", TokenKind::KwInt},
    {"interface", TokenKind::KwInterface},
    {"internal", TokenKind::KwInternal},
    {"is", TokenKind::KwIs},
    {"isize", TokenKind::KwNInt},
    {"long", TokenKind::KwLong},
    {"move", TokenKind::KwMove},
    {"namespace", TokenKind::KwNamespace},
    {"new", TokenKind::KwNew},
    {"nint", TokenKind::KwNInt},
    {"noheap", TokenKind::KwNoHeap},
    {"noinline", TokenKind::KwNoInline},
    {"nuint", TokenKind::KwNUInt},
    {"null", TokenKind::KwNull},
    {"offsetof", TokenKind::KwOffsetof},
    {"operator", TokenKind::KwOperator},
    {"override", TokenKind::KwOverride},
    {"owned", TokenKind::KwOwned},
    {"private", TokenKind::KwPrivate},
    {"protected", TokenKind::KwProtected},
    {"public", TokenKind::KwPublic},
    {"raii", TokenKind::KwRaii},
    {"readonly", TokenKind::KwReadonly},
    {"return", TokenKind::KwReturn},
    {"sbyte", TokenKind::KwSByte},
    {"sealed", TokenKind::KwSealed},
    {"set", TokenKind::KwSet},
    {"short", TokenKind::KwShort},
    {"sizeof", TokenKind::KwSizeof},
    {"stackalloc", TokenKind::KwStackalloc},
    {"static", TokenKind::KwStatic},
    {"static_assert", TokenKind::KwStaticAssert},
    {"string", TokenKind::KwString},
    {"struct", TokenKind::KwStruct},
    {"switch", TokenKind::KwSwitch},
    {"this", TokenKind::KwThis},
    {"throw", TokenKind::KwThrow},
    {"true", TokenKind::KwTrue},
    {"try", TokenKind::KwTry},
    {"u128", TokenKind::KwUInt128},
    {"u16", TokenKind::KwUShort},
    {"u32", TokenKind::KwUInt},
    {"u64", TokenKind::KwULong},
    {"u8", TokenKind::KwByte},
    {"uint", TokenKind::KwUInt},
    {"ulong", TokenKind::KwULong},
    {"ushort", TokenKind::KwUShort},
    {"using", TokenKind::KwUsing},
    {"usize", TokenKind::KwNUInt},
    {"var", TokenKind::KwVar},
    {"vectorcall", TokenKind::KwVectorCall},
    {"virtual", TokenKind::KwVirtual},
    {"void", TokenKind::KwVoid},
    {"volatile", TokenKind::KwVolatile},
    {"while", TokenKind::KwWhile},
}};

} // namespace

TokenKind keywordKind(std::string_view text) noexcept
{
    const auto iterator = std::lower_bound(keywords.begin(), keywords.end(), text,
                                           [](const KeywordEntry& entry, std::string_view value)
                                           {
                                               return entry.text < value;
                                           });
    return iterator != keywords.end() && iterator->text == text ? iterator->kind : TokenKind::Identifier;
}

Lexer::Lexer(const source::SourceFile& sourceFile, diagnostics::DiagnosticEngine& diagnostics) noexcept
    : sourceFile_(sourceFile), diagnostics_(diagnostics), buffer_(sourceFile.buffer())
{
    if (buffer_.size() >= 3 && static_cast<unsigned char>(buffer_[0]) == 0xEF &&
        static_cast<unsigned char>(buffer_[1]) == 0xBB && static_cast<unsigned char>(buffer_[2]) == 0xBF)
    {
        offset_ = 3;
    }
}

std::vector<Token> Lexer::lexAll()
{
    std::vector<Token> tokens;
    tokens.reserve(buffer_.size() / 4U + 1U);

    while (true)
    {
        Token token = nextToken();
        const bool done = token.kind() == TokenKind::EndOfFile;
        tokens.push_back(std::move(token));
        if (done)
        {
            break;
        }
    }

    return tokens;
}

Token Lexer::nextToken()
{
    if (insideAssemblyBody_)
    {
        return lexAssemblyBodyToken();
    }

    skipTrivia();
    // L-011: a conditional region still open at the end of the file. / Una region condicional abierta al final.
    if (isAtEnd() && !conditions_.empty() && !reportedUnterminatedCondition_)
    {
        reportedUnterminatedCondition_ = true;
        reportInvalid(conditions_.back().begin, conditions_.back().begin + 1, "#if without a matching #endif");
    }

    const std::uint32_t begin = offset_;
    if (isAtEnd())
    {
        awaitingAssemblyBrace_ = false;
        assemblyHeaderParenthesisDepth_ = 0;
        return Token(TokenKind::EndOfFile, range(begin, begin), {});
    }

    Token token = Token(TokenKind::Invalid, range(begin, begin), {});
    if (current() == 'u' && peek() == '8' && peek(2) == '"')
    {
        // NS304-T10-F01: `u8"..."` is a typed UTF-8 literal, not the `byte` keyword + string.
        token = lexUtf8String(begin);
    }
    else if (current() == '@' && isIdentifierStart(peek()))
    {
        // L-095: C#-style verbatim identifier (`@out`, `@in`, ...) lets keyword names be spelled as identifiers.
        advance();
        const std::uint32_t identifierBegin = offset_;
        advance();
        while (isIdentifierPart(current()))
        {
            advance();
        }
        token = Token(TokenKind::Identifier, range(begin, offset_), text(identifierBegin, offset_));
    }
    else if (isIdentifierStart(current()))
    {
        token = lexIdentifierOrKeyword(begin);
    }
    else if (isDecimalDigit(current()))
    {
        token = lexNumber(begin);
    }
    else if (current() == '\'')
    {
        token = lexCharacter(begin);
    }
    else if (current() == '"')
    {
        token = lexString(begin);
    }
    else if (current() == '$' && peek() == '"')
    {
        // NS304-T10-F02: `$"""..."""` (tres o mas comillas) es un raw interpolated string.
        token = peek(2) == '"' && peek(3) == '"' ? lexRawInterpolatedString(begin) : lexInterpolatedString(begin);
    }
    else
    {
        token = lexOperatorOrPunctuation(begin);
    }

    if (awaitingAssemblyBrace_)
    {
        if (token.kind() == TokenKind::LeftBrace && assemblyHeaderParenthesisDepth_ == 0)
        {
            insideAssemblyBody_ = true;
            assemblyBraceDepth_ = 1;
            awaitingAssemblyBrace_ = false;
        }
        else if (token.kind() == TokenKind::LeftParen)
        {
            ++assemblyHeaderParenthesisDepth_;
        }
        else if (token.kind() == TokenKind::RightParen && assemblyHeaderParenthesisDepth_ != 0)
        {
            --assemblyHeaderParenthesisDepth_;
        }
        else if (assemblyHeaderParenthesisDepth_ == 0)
        {
            awaitingAssemblyBrace_ = false;
        }
    }
    else if (token.kind() == TokenKind::Identifier && token.lexeme() == "asm")
    {
        // `asm` remains contextual. A parenthesized target/dialect header may precede the body;
        // otherwise any real token other than `{` cancels assembly mode.
        awaitingAssemblyBrace_ = true;
        assemblyHeaderParenthesisDepth_ = 0;
    }

    return token;
}

Token Lexer::lexAssemblyBodyToken()
{
    const std::uint32_t begin = offset_;
    if (isAtEnd())
    {
        return Token(TokenKind::EndOfFile, range(begin, begin), {});
    }

    if (current() == '\r' || current() == '\n')
    {
        const char first = advance();
        if (first == '\r' && current() == '\n')
        {
            advance();
        }
        return Token(TokenKind::AssemblyNewLine, range(begin, offset_), text(begin, offset_));
    }

    // Emit one exact physical-line fragment. Inner braces remain part of the raw text while their
    // depth protects the outer statement terminator. The sole outer `}` is returned as ordinary
    // punctuation so the parser keeps ownership of the grammatical boundary.
    while (!isAtEnd() && current() != '\r' && current() != '\n')
    {
        if (current() == '{')
        {
            ++assemblyBraceDepth_;
            advance();
            continue;
        }
        if (current() == '}')
        {
            if (assemblyBraceDepth_ == 1)
            {
                if (offset_ != begin)
                {
                    return Token(TokenKind::AssemblyText, range(begin, offset_), text(begin, offset_));
                }
                advance();
                insideAssemblyBody_ = false;
                assemblyBraceDepth_ = 0;
                return Token(TokenKind::RightBrace, range(begin, offset_), text(begin, offset_));
            }
            --assemblyBraceDepth_;
            advance();
            continue;
        }
        advance();
    }

    return Token(TokenKind::AssemblyText, range(begin, offset_), text(begin, offset_));
}

bool Lexer::isAtEnd() const noexcept
{
    return offset_ >= buffer_.size();
}

char Lexer::current() const noexcept
{
    return isAtEnd() ? '\0' : buffer_[offset_];
}

char Lexer::peek(std::uint32_t distance) const noexcept
{
    const std::size_t index = static_cast<std::size_t>(offset_) + distance;
    return index >= buffer_.size() ? '\0' : buffer_[index];
}

char Lexer::advance() noexcept
{
    const char value = current();
    if (!isAtEnd())
    {
        ++offset_;
    }
    return value;
}

bool Lexer::match(char expected) noexcept
{
    if (current() != expected)
    {
        return false;
    }

    ++offset_;
    return true;
}

SourceLocation Lexer::location(std::uint32_t offset) const noexcept
{
    return SourceLocation(sourceFile_.id(), offset);
}

SourceRange Lexer::range(std::uint32_t begin, std::uint32_t end) const noexcept
{
    return SourceRange(location(begin), location(end));
}

std::string_view Lexer::text(std::uint32_t begin, std::uint32_t end) const noexcept
{
    return buffer_.substr(begin, end - begin);
}

// EN: L-011. True when only spaces or tabs precede the current offset on its line: a directive must start a line.
// ES: L-011. Verdadero si solo espacios o tabuladores preceden al desplazamiento actual en su linea.
bool Lexer::atLineStart() const noexcept
{
    for (std::uint32_t index = offset_; index > 0; --index)
    {
        const char previous = buffer_[index - 1];
        if (previous == '\n')
        {
            return true;
        }
        if (previous != ' ' && previous != '\t')
        {
            return false;
        }
    }
    return true;
}

bool Lexer::conditionActive() const noexcept
{
    return conditions_.empty() || conditions_.back().active;
}

// EN: L-011. Evaluates a C#-style condition: symbols (true when #define'd), `true`, `false`, `!`, `&&`, `||`, `==`,
//     `!=` and parentheses, with C#'s precedence (! > ==/!= > && > ||). An explicit operand stack keeps it
//     iterative. nullopt for a malformed condition.
// ES: L-011. Evalua una condicion al estilo C#: simbolos (verdaderos si se definieron), `true`, `false`, `!`, `&&`,
//     `||`, `==`, `!=` y parentesis, con la precedencia de C#. nullopt si la condicion esta mal formada.
std::optional<bool> Lexer::evaluateDirectiveCondition(std::string_view expression) const
{
    // Shunting-yard over tokens: operands are booleans, operators !, ==, !=, &&, ||, parentheses.
    std::vector<std::string> output;
    std::vector<std::string> operators;
    const auto precedence = [](const std::string& op)
    {
        if (op == "!")
        {
            return 4;
        }
        if (op == "==" || op == "!=")
        {
            return 3;
        }
        if (op == "&&")
        {
            return 2;
        }
        if (op == "||")
        {
            return 1;
        }
        return 0;
    };
    bool expectOperand = true;
    std::size_t index = 0;
    while (index < expression.size())
    {
        const char c = expression[index];
        if (c == ' ' || c == '\t' || c == '\r')
        {
            ++index;
            continue;
        }
        if (std::isalpha(static_cast<unsigned char>(c)) || c == '_')
        {
            std::size_t end = index;
            while (end < expression.size() &&
                   (std::isalnum(static_cast<unsigned char>(expression[end])) || expression[end] == '_'))
            {
                ++end;
            }
            const std::string name(expression.substr(index, end - index));
            if (!expectOperand)
            {
                return std::nullopt;
            }
            const bool value = name == "true" ||
                               (name != "false" && std::find(defines_.begin(), defines_.end(), name) != defines_.end());
            output.push_back(value ? "1" : "0");
            expectOperand = false;
            index = end;
            continue;
        }
        std::string op;
        if (c == '(' || c == ')' || c == '!')
        {
            op = std::string(1, c);
        }
        if (index + 1 < expression.size())
        {
            const std::string two(expression.substr(index, 2));
            if (two == "&&" || two == "||" || two == "==" || two == "!=")
            {
                op = two;
            }
        }
        if (op.empty())
        {
            return std::nullopt;
        }
        index += op.size();
        if (op == "(")
        {
            if (!expectOperand)
            {
                return std::nullopt;
            }
            operators.push_back(op);
            continue;
        }
        if (op == "!")
        {
            if (!expectOperand)
            {
                return std::nullopt;
            }
            operators.push_back(op);
            continue;
        }
        if (op == ")")
        {
            if (expectOperand)
            {
                return std::nullopt;
            }
            while (!operators.empty() && operators.back() != "(")
            {
                output.push_back(operators.back());
                operators.pop_back();
            }
            if (operators.empty())
            {
                return std::nullopt;
            }
            operators.pop_back();
            continue;
        }
        if (expectOperand)
        {
            return std::nullopt;
        }
        while (!operators.empty() && operators.back() != "(" && precedence(operators.back()) >= precedence(op))
        {
            output.push_back(operators.back());
            operators.pop_back();
        }
        operators.push_back(op);
        expectOperand = true;
    }
    if (expectOperand)
    {
        return std::nullopt;
    }
    while (!operators.empty())
    {
        if (operators.back() == "(")
        {
            return std::nullopt;
        }
        output.push_back(operators.back());
        operators.pop_back();
    }
    std::vector<bool> stack;
    for (const auto& item : output)
    {
        if (item == "1" || item == "0")
        {
            stack.push_back(item == "1");
            continue;
        }
        if (item == "!")
        {
            if (stack.empty())
            {
                return std::nullopt;
            }
            stack.back() = !stack.back();
            continue;
        }
        if (stack.size() < 2)
        {
            return std::nullopt;
        }
        const bool right = stack.back();
        stack.pop_back();
        const bool left = stack.back();
        stack.back() = item == "&&"   ? (left && right)
                       : item == "||" ? (left || right)
                       : item == "==" ? (left == right)
                                      : (left != right);
    }
    if (stack.size() != 1)
    {
        return std::nullopt;
    }
    return stack.back();
}

// EN: L-011. Processes the directive that starts at offset_ (`#` at the start of a line) and, while the current
//     region is inactive, skips whole lines until the next directive. Lines of an inactive region are not lexed.
// ES: L-011. Procesa la directiva que empieza en offset_ y, mientras la region actual esta inactiva, salta lineas
//     completas hasta la siguiente directiva. Las lineas de una region inactiva no se analizan lexicamente.
void Lexer::processDirectiveLine()
{
    while (true)
    {
        const std::uint32_t begin = offset_;
        std::uint32_t end = offset_;
        while (end < buffer_.size() && buffer_[end] != '\n')
        {
            ++end;
        }
        std::string_view line = buffer_.substr(begin + 1, end - begin - 1);
        if (const auto comment = line.find("//"); comment != std::string_view::npos)
        {
            line = line.substr(0, comment);
        }
        while (!line.empty() && (line.front() == ' ' || line.front() == '\t'))
        {
            line.remove_prefix(1);
        }
        while (!line.empty() && (line.back() == ' ' || line.back() == '\t' || line.back() == '\r'))
        {
            line.remove_suffix(1);
        }
        std::size_t nameEnd = 0;
        while (nameEnd < line.size() && std::isalpha(static_cast<unsigned char>(line[nameEnd])))
        {
            ++nameEnd;
        }
        const std::string_view name = line.substr(0, nameEnd);
        std::string_view argument = line.substr(nameEnd);
        while (!argument.empty() && (argument.front() == ' ' || argument.front() == '\t'))
        {
            argument.remove_prefix(1);
        }
        offset_ = end;
        const auto condition = [&]() -> bool
        {
            const auto value = evaluateDirectiveCondition(argument);
            if (!value)
            {
                reportInvalid(begin, end, "malformed preprocessing condition '" + std::string(argument) + "'");
            }
            return value.value_or(false);
        };
        if (name == "if")
        {
            const bool parent = conditionActive();
            const bool value = parent && condition();
            conditions_.push_back(ConditionFrame{parent, value, value, false, begin});
        }
        else if (name == "elif" || name == "else")
        {
            if (conditions_.empty() || conditions_.back().sawElse)
            {
                reportInvalid(begin, end, "#" + std::string(name) + " without a matching #if");
            }
            else
            {
                auto& frame = conditions_.back();
                const bool value = name == "else" ? true : (frame.parentActive && !frame.taken && condition());
                frame.active = frame.parentActive && !frame.taken && value;
                frame.taken = frame.taken || frame.active;
                frame.sawElse = name == "else";
            }
        }
        else if (name == "endif")
        {
            if (conditions_.empty())
            {
                reportInvalid(begin, end, "#endif without a matching #if");
            }
            else
            {
                conditions_.pop_back();
            }
        }
        else if (name == "define" || name == "undef")
        {
            if (conditionActive())
            {
                const std::string symbol(argument);
                if (symbol.empty() ||
                    !(std::isalpha(static_cast<unsigned char>(symbol.front())) || symbol.front() == '_'))
                {
                    reportInvalid(begin, end, "#" + std::string(name) + " requires a symbol");
                }
                else if (name == "define")
                {
                    if (std::find(defines_.begin(), defines_.end(), symbol) == defines_.end())
                    {
                        defines_.push_back(symbol);
                    }
                }
                else
                {
                    std::erase(defines_, symbol);
                }
            }
        }
        else if (conditionActive())
        {
            reportInvalid(begin, end, "unknown preprocessing directive '#" + std::string(name) + "'");
        }
        if (conditionActive())
        {
            return;
        }
        // Inactive region: skip lines until one that starts with `#`. / Region inactiva: salta lineas.
        while (offset_ < buffer_.size())
        {
            ++offset_;
            std::uint32_t first = offset_;
            while (first < buffer_.size() && (buffer_[first] == ' ' || buffer_[first] == '\t'))
            {
                ++first;
            }
            if (first < buffer_.size() && buffer_[first] == '#')
            {
                offset_ = first;
                break;
            }
            while (offset_ < buffer_.size() && buffer_[offset_] != '\n')
            {
                ++offset_;
            }
        }
        if (offset_ >= buffer_.size())
        {
            return;
        }
    }
}

void Lexer::skipTrivia()
{
    while (!isAtEnd())
    {
        const char value = current();
        // L-011: a `#` that starts a line is a conditional-compilation directive. / Una directiva.
        if (value == '#' && atLineStart())
        {
            processDirectiveLine();
            continue;
        }
        if (value == ' ' || value == '\t' || value == '\v' || value == '\f' || value == '\n' || value == '\r')
        {
            advance();
            continue;
        }

        if (value == '/' && peek() == '/')
        {
            skipLineComment();
            continue;
        }

        if (value == '/' && peek() == '*')
        {
            if (!skipBlockComment())
            {
                return;
            }
            continue;
        }

        return;
    }
}

void Lexer::skipLineComment()
{
    advance();
    advance();

    while (!isAtEnd() && current() != '\n' && current() != '\r')
    {
        advance();
    }
}

bool Lexer::skipBlockComment()
{
    const std::uint32_t begin = offset_;
    advance();
    advance();

    while (!isAtEnd())
    {
        if (current() == '*' && peek() == '/')
        {
            advance();
            advance();
            return true;
        }
        advance();
    }

    diagnostics_.report(diagnostics::DiagnosticId::UnterminatedBlockComment, diagnostics::DiagnosticSeverity::Error,
                        range(begin, offset_), "unterminated block comment");
    return false;
}

Token Lexer::lexIdentifierOrKeyword(std::uint32_t begin)
{
    advance();
    while (isIdentifierPart(current()))
    {
        advance();
    }

    const std::string_view lexeme = text(begin, offset_);
    return Token(keywordKind(lexeme), range(begin, offset_), lexeme);
}

Token Lexer::lexNumber(std::uint32_t begin)
{
    int base = 10;
    std::uint32_t digitsBegin = begin;
    bool prefixed = false;
    if (std::optional<Token> token = lexPrefixedNumber(begin, base, digitsBegin, prefixed))
    {
        return std::move(*token);
    }
    if (!prefixed)
    {
        if (std::optional<Token> token = lexDecimalNumber(begin))
        {
            return std::move(*token);
        }
    }
    return lexIntegerNumber(begin, digitsBegin, base);
}

std::optional<Token> Lexer::lexPrefixedNumber(std::uint32_t begin, int& base, std::uint32_t& digitsBegin,
                                              bool& prefixed)
{
    if (current() == '0' && (peek() == 'x' || peek() == 'X'))
    {
        prefixed = true;
        base = 16;
        advance();
        advance();
        digitsBegin = offset_;
        while (isHexDigit(current()))
        {
            advance();
        }

        if (digitsBegin == offset_)
        {
            reportInvalid(begin, offset_, "hexadecimal literal requires at least one hexadecimal digit",
                          diagnostics::DiagnosticId::InvalidNumericLiteral);
            return Token(TokenKind::Invalid, range(begin, offset_), text(begin, offset_));
        }
    }
    else if (current() == '0' && (peek() == 'b' || peek() == 'B'))
    {
        prefixed = true;
        base = 2;
        advance();
        advance();
        digitsBegin = offset_;
        while (current() == '0' || current() == '1')
        {
            advance();
        }

        if (digitsBegin == offset_)
        {
            reportInvalid(begin, offset_, "binary literal requires at least one binary digit",
                          diagnostics::DiagnosticId::InvalidNumericLiteral);
            return Token(TokenKind::Invalid, range(begin, offset_), text(begin, offset_));
        }
    }
    return std::nullopt;
}

std::optional<Token> Lexer::lexDecimalNumber(std::uint32_t begin)
{
    while (isDecimalDigit(current()))
    {
        advance();
    }

    bool floating = false;
    if (current() == '.' && isDecimalDigit(peek()))
    {
        floating = true;
        advance();
        while (isDecimalDigit(current()))
        {
            advance();
        }
    }

    if (current() == 'e' || current() == 'E')
    {
        floating = true;
        advance();
        if (current() == '+' || current() == '-')
        {
            advance();
        }

        const std::uint32_t exponentBegin = offset_;
        while (isDecimalDigit(current()))
        {
            advance();
        }

        if (exponentBegin == offset_)
        {
            reportInvalid(begin, offset_, "floating literal exponent requires decimal digits",
                          diagnostics::DiagnosticId::InvalidNumericLiteral);
            return Token(TokenKind::Invalid, range(begin, offset_), text(begin, offset_));
        }
    }

    // NS304-T15-F02: `m`/`M` marks an exact decimal literal; the lexeme keeps the suffix.
    if (current() == 'f' || current() == 'F' || current() == 'm' || current() == 'M')
    {
        floating = true;
        advance();
    }

    if (floating)
    {
        const std::string lexeme(text(begin, offset_));
        char* end = nullptr;
        const double value = std::strtod(lexeme.c_str(), &end);
        if (end == nullptr || static_cast<std::size_t>(end - lexeme.c_str()) == 0)
        {
            reportInvalid(begin, offset_, "invalid floating-point literal",
                          diagnostics::DiagnosticId::InvalidNumericLiteral);
            return Token(TokenKind::Invalid, range(begin, offset_), text(begin, offset_));
        }
        return Token(TokenKind::FloatingLiteral, range(begin, offset_), text(begin, offset_), value);
    }
    return std::nullopt;
}

Token Lexer::lexIntegerNumber(std::uint32_t begin, std::uint32_t digitsBegin, int base)
{
    const std::uint32_t digitsEnd = offset_;
    std::string suffix;
    while ((current() == 'u' || current() == 'U' || current() == 'l' || current() == 'L') && suffix.size() < 2)
    {
        suffix.push_back(current());
        advance();
    }

    bool suffixValid = suffix.empty() || suffix == "u" || suffix == "U" || suffix == "l" || suffix == "L" ||
                       suffix == "ul" || suffix == "uL" || suffix == "Ul" || suffix == "UL" || suffix == "lu" ||
                       suffix == "lU" || suffix == "Lu" || suffix == "LU";

    if (!suffixValid || current() == 'u' || current() == 'U' || current() == 'l' || current() == 'L')
    {
        while (current() == 'u' || current() == 'U' || current() == 'l' || current() == 'L')
        {
            advance();
        }
        reportInvalid(begin, offset_, "invalid integer literal suffix",
                      diagnostics::DiagnosticId::InvalidNumericLiteral);
        return Token(TokenKind::Invalid, range(begin, offset_), text(begin, offset_));
    }

    std::uint64_t value = 0;
    const std::string_view digits = text(digitsBegin, digitsEnd);
    const auto result = std::from_chars(digits.data(), digits.data() + digits.size(), value, base);
    if (result.ec != std::errc() || result.ptr != digits.data() + digits.size())
    {
        reportInvalid(begin, offset_, "integer literal is not representable as an unsigned 64-bit value",
                      diagnostics::DiagnosticId::InvalidNumericLiteral);
        return Token(TokenKind::Invalid, range(begin, offset_), text(begin, offset_));
    }

    return Token(TokenKind::IntegerLiteral, range(begin, offset_), text(begin, offset_), value);
}

Token Lexer::lexCharacter(std::uint32_t begin)
{
    advance();
    std::uint8_t value = 0;
    bool valid = true;

    if (isAtEnd() || current() == '\n' || current() == '\r' || current() == '\'')
    {
        valid = false;
    }
    else if (current() == '\\')
    {
        advance();
        valid = decodeEscapeByte(value, begin);
    }
    else
    {
        const unsigned char raw = static_cast<unsigned char>(advance());
        valid = raw >= 0x20 && raw <= 0x7E && raw != '\\' && raw != '\'';
        value = raw;
    }

    if (!match('\''))
    {
        valid = false;
        while (!isAtEnd() && current() != '\'' && current() != '\n' && current() != '\r')
        {
            advance();
        }
        match('\'');
    }

    if (!valid)
    {
        diagnostics_.report(diagnostics::DiagnosticId::InvalidCharacterLiteral, diagnostics::DiagnosticSeverity::Error,
                            range(begin, offset_),
                            "invalid character literal; exactly one ASCII char or supported escape is required");
        return Token(TokenKind::Invalid, range(begin, offset_), text(begin, offset_));
    }

    return Token(TokenKind::CharacterLiteral, range(begin, offset_), text(begin, offset_), value);
}

Token Lexer::lexUtf8String(std::uint32_t begin)
{
    advance(); // 'u'
    advance(); // '8'
    Token string = lexString(begin);
    if (string.kind() == TokenKind::Invalid)
    {
        return string;
    }
    return Token(TokenKind::Utf8StringLiteral, string.range(), string.lexeme(), string.value());
}

Token Lexer::lexString(std::uint32_t begin)
{
    if (current() == '"' && peek() == '"' && peek(2) == '"')
    {
        return lexRawString(begin);
    }
    advance();
    std::string decoded;
    bool valid = true;

    while (!isAtEnd() && current() != '"' && current() != '\n' && current() != '\r')
    {
        if (current() == '\\')
        {
            advance();
            if (!decodeEscape(decoded, begin))
            {
                valid = false;
            }
            continue;
        }

        const unsigned char raw = static_cast<unsigned char>(advance());
        if (raw < 0x20)
        {
            valid = false;
            decoded.push_back(static_cast<char>(raw));
            continue;
        }
        if (raw < 0x80)
        {
            decoded.push_back(static_cast<char>(raw));
            continue;
        }

        // Stage 41 source strings accept well-formed UTF-8 and preserve the encoded
        // bytes verbatim. `char` remains an 8-bit code unit; Unicode scalar-value
        // decoding is deliberately outside this stage.
        unsigned continuationCount = 0;
        unsigned char secondMinimum = 0x80;
        unsigned char secondMaximum = 0xBF;
        if (raw >= 0xC2 && raw <= 0xDF)
        {
            continuationCount = 1;
        }
        else if (raw >= 0xE0 && raw <= 0xEF)
        {
            continuationCount = 2;
            if (raw == 0xE0)
            {
                secondMinimum = 0xA0;
            }
            if (raw == 0xED)
            {
                secondMaximum = 0x9F;
            }
        }
        else if (raw >= 0xF0 && raw <= 0xF4)
        {
            continuationCount = 3;
            if (raw == 0xF0)
            {
                secondMinimum = 0x90;
            }
            if (raw == 0xF4)
            {
                secondMaximum = 0x8F;
            }
        }
        else
        {
            valid = false;
        }

        decoded.push_back(static_cast<char>(raw));
        for (unsigned index = 0; index < continuationCount; ++index)
        {
            if (isAtEnd())
            {
                valid = false;
                break;
            }
            const unsigned char continuation = static_cast<unsigned char>(current());
            const unsigned char minimum = index == 0 ? secondMinimum : 0x80;
            const unsigned char maximum = index == 0 ? secondMaximum : 0xBF;
            if (continuation < minimum || continuation > maximum)
            {
                valid = false;
                break;
            }
            decoded.push_back(advance());
        }
    }

    if (!match('"'))
    {
        valid = false;
    }

    if (!valid)
    {
        diagnostics_.report(diagnostics::DiagnosticId::InvalidStringLiteral, diagnostics::DiagnosticSeverity::Error,
                            range(begin, offset_), "invalid or unterminated string literal");
        return Token(TokenKind::Invalid, range(begin, offset_), text(begin, offset_));
    }

    return Token(TokenKind::StringLiteral, range(begin, offset_), text(begin, offset_), std::move(decoded));
}

std::uint32_t Lexer::lexRawStringDelimiter()
{
    std::uint32_t delimiterWidth = 0;
    while (peek(delimiterWidth) == '"')
    {
        ++delimiterWidth;
    }
    if (delimiterWidth == 6 && offset_ + delimiterWidth == buffer_.size())
    {
        // Six quotes at EOF are the empty triple-quoted spelling: the first
        // three open the literal and the remaining three close it.
        delimiterWidth = 3;
    }
    for (std::uint32_t index = 0; index < delimiterWidth; ++index)
    {
        advance();
    }
    return delimiterWidth;
}

void Lexer::appendRawStringByte(std::string& decoded, bool& valid)
{
    const unsigned char raw = static_cast<unsigned char>(advance());
    if (raw < 0x20)
    {
        if (raw != '\t' && raw != '\n' && raw != '\r')
        {
            valid = false;
        }
        decoded.push_back(static_cast<char>(raw));
        return;
    }
    if (raw < 0x80)
    {
        decoded.push_back(static_cast<char>(raw));
        return;
    }
    unsigned continuationCount = 0;
    unsigned char secondMinimum = 0x80;
    unsigned char secondMaximum = 0xBF;
    if (raw >= 0xC2 && raw <= 0xDF)
    {
        continuationCount = 1;
    }
    else if (raw >= 0xE0 && raw <= 0xEF)
    {
        continuationCount = 2;
        if (raw == 0xE0)
        {
            secondMinimum = 0xA0;
        }
        if (raw == 0xED)
        {
            secondMaximum = 0x9F;
        }
    }
    else if (raw >= 0xF0 && raw <= 0xF4)
    {
        continuationCount = 3;
        if (raw == 0xF0)
        {
            secondMinimum = 0x90;
        }
        if (raw == 0xF4)
        {
            secondMaximum = 0x8F;
        }
    }
    else
    {
        valid = false;
    }
    decoded.push_back(static_cast<char>(raw));
    for (unsigned index = 0; index < continuationCount; ++index)
    {
        if (isAtEnd())
        {
            valid = false;
            break;
        }
        const unsigned char continuation = static_cast<unsigned char>(current());
        const unsigned char minimum = index == 0 ? secondMinimum : 0x80;
        const unsigned char maximum = index == 0 ? secondMaximum : 0xBF;
        if (continuation < minimum || continuation > maximum)
        {
            valid = false;
            break;
        }
        decoded.push_back(advance());
    }
}

Token Lexer::lexRawString(std::uint32_t begin)
{
    const std::uint32_t delimiterWidth = lexRawStringDelimiter();
    std::string decoded;
    bool valid = true;
    while (!isAtEnd())
    {
        if (current() == '"')
        {
            std::uint32_t quoteCount = 0;
            while (peek(quoteCount) == '"')
            {
                ++quoteCount;
            }
            if (quoteCount >= delimiterWidth)
            {
                for (std::uint32_t index = 0; index < delimiterWidth; ++index)
                {
                    advance();
                }
                if (!valid)
                {
                    diagnostics_.report(diagnostics::DiagnosticId::InvalidStringLiteral,
                                        diagnostics::DiagnosticSeverity::Error, range(begin, offset_),
                                        "raw string literal contains an invalid control byte or UTF-8 sequence");
                    return Token(TokenKind::Invalid, range(begin, offset_), text(begin, offset_));
                }
                return Token(TokenKind::StringLiteral, range(begin, offset_), text(begin, offset_), std::move(decoded));
            }
        }

        appendRawStringByte(decoded, valid);
    }

    diagnostics_.report(diagnostics::DiagnosticId::InvalidStringLiteral, diagnostics::DiagnosticSeverity::Error,
                        range(begin, offset_), "invalid or unterminated raw string literal");
    return Token(TokenKind::Invalid, range(begin, offset_), text(begin, offset_));
}

Token Lexer::lexInterpolatedString(std::uint32_t begin)
{
    // Keep the complete decoded template in one token. Parsing the holes belongs to the T01
    // static-handler lowering pass, which needs brace nesting and format text as a unit.
    advance(); // '$'
    advance(); // opening quote
    std::string decoded;
    bool valid = true;
    bool unmatchedClosingBrace = false;
    bool invalidLiteralBytes = false;
    std::uint32_t braceDepth = 0;
    while (!isAtEnd() && current() != '\n' && current() != '\r')
    {
        if (current() == '"' && braceDepth == 0)
        {
            advance();
            if (unmatchedClosingBrace)
            {
                diagnostics_.report(diagnostics::DiagnosticId::InvalidStringLiteral,
                                    diagnostics::DiagnosticSeverity::Error, range(begin, offset_),
                                    "interpolated string literal contains an unmatched closing brace");
            }
            if (invalidLiteralBytes)
            {
                diagnostics_.report(diagnostics::DiagnosticId::InvalidStringLiteral,
                                    diagnostics::DiagnosticSeverity::Error, range(begin, offset_),
                                    "interpolated string literal contains an invalid control byte or UTF-8 sequence");
            }
            return valid ? Token(TokenKind::InterpolatedStringLiteral, range(begin, offset_), text(begin, offset_),
                                 std::move(decoded))
                         : Token(TokenKind::Invalid, range(begin, offset_), text(begin, offset_));
        }
        if (current() == '\\')
        {
            // Outside a hole this is an interpolated-string escape. Inside a hole it belongs
            // to the embedded expression (most importantly to an embedded string/char literal)
            // and must survive until that expression is lexed on its own by the parser.
            if (braceDepth != 0)
            {
                decoded.push_back(advance());
                if (!isAtEnd())
                {
                    decoded.push_back(advance());
                }
                else
                {
                    valid = false;
                }
            }
            else
            {
                advance();
                if (!decodeEscape(decoded, begin))
                {
                    valid = false;
                }
            }
            continue;
        }
        if (current() == '{')
        {
            if (peek() == '{')
            {
                advance();
                advance();
                decoded += "{{";
                continue;
            }
            ++braceDepth;
            decoded.push_back(advance());
            continue;
        }
        if (current() == '}')
        {
            if (peek() == '}' && braceDepth == 0)
            {
                advance();
                advance();
                decoded += "}}";
                continue;
            }
            if (braceDepth == 0)
            {
                valid = false;
                unmatchedClosingBrace = true;
            }
            else
            {
                --braceDepth;
            }
            decoded.push_back(advance());
            continue;
        }
        if (braceDepth != 0)
        {
            decoded.push_back(advance());
            continue;
        }
        bool validByte = static_cast<unsigned char>(current()) >= 0x20;
        appendRawStringByte(decoded, validByte);
        if (!validByte)
        {
            valid = false;
            invalidLiteralBytes = true;
        }
    }
    valid = false;
    diagnostics_.report(diagnostics::DiagnosticId::InvalidStringLiteral, diagnostics::DiagnosticSeverity::Error,
                        range(begin, offset_), "invalid or unterminated interpolated string literal");
    return Token(TokenKind::Invalid, range(begin, offset_), text(begin, offset_));
}

Token Lexer::lexRawInterpolatedString(std::uint32_t begin)
{
    // NS304-T10-F02: raw interpolated string `$"""..."""` (o mas comillas). El contenido es crudo
    // (sin escapes) y conserva los huecos `{expr}` / las llaves literales `{{`/`}}`, igual que
    // lexInterpolatedString; la unica diferencia es el delimitador de comillas y la ausencia de
    // decodificacion de escapes.
    advance(); // '$'
    std::uint32_t delimiterWidth = 0;
    while (peek(delimiterWidth) == '"')
    {
        ++delimiterWidth;
    }
    for (std::uint32_t index = 0; index < delimiterWidth; ++index)
    {
        advance();
    }

    std::string decoded;
    bool valid = true;
    bool unmatchedClosingBrace = false;
    bool invalidEncoding = false;
    std::uint32_t braceDepth = 0;
    while (!isAtEnd())
    {
        if (current() == '"' && braceDepth == 0)
        {
            std::uint32_t quoteCount = 0;
            while (peek(quoteCount) == '"')
            {
                ++quoteCount;
            }
            if (quoteCount >= delimiterWidth)
            {
                for (std::uint32_t index = 0; index < delimiterWidth; ++index)
                {
                    advance();
                }
                if (!valid)
                {
                    diagnostics_.report(
                        diagnostics::DiagnosticId::InvalidStringLiteral, diagnostics::DiagnosticSeverity::Error,
                        range(begin, offset_),
                        unmatchedClosingBrace ? "raw interpolated string literal contains an unmatched closing brace"
                        : invalidEncoding     ? "raw interpolated string literal contains an invalid UTF-8 sequence"
                                              : "raw interpolated string literal contains an invalid control byte");
                    return Token(TokenKind::Invalid, range(begin, offset_), text(begin, offset_));
                }
                return Token(TokenKind::InterpolatedStringLiteral, range(begin, offset_), text(begin, offset_),
                             std::move(decoded));
            }
        }
        if (current() == '{')
        {
            if (peek() == '{')
            {
                advance();
                advance();
                decoded += "{{";
                continue;
            }
            ++braceDepth;
            decoded.push_back(advance());
            continue;
        }
        if (current() == '}')
        {
            if (peek() == '}' && braceDepth == 0)
            {
                advance();
                advance();
                decoded += "}}";
                continue;
            }
            if (braceDepth == 0)
            {
                valid = false;
                unmatchedClosingBrace = true;
            }
            else
            {
                --braceDepth;
            }
            decoded.push_back(advance());
            continue;
        }
        if (braceDepth == 0 && static_cast<unsigned char>(current()) >= 0x80)
        {
            bool validByte = true;
            appendRawStringByte(decoded, validByte);
            if (!validByte)
            {
                valid = false;
                invalidEncoding = true;
            }
            continue;
        }
        const unsigned char raw = static_cast<unsigned char>(advance());
        if (raw < 0x20 && raw != '\t' && raw != '\n' && raw != '\r')
        {
            valid = false;
        }
        decoded.push_back(static_cast<char>(raw));
    }
    diagnostics_.report(diagnostics::DiagnosticId::InvalidStringLiteral, diagnostics::DiagnosticSeverity::Error,
                        range(begin, offset_), "invalid or unterminated raw interpolated string literal");
    return Token(TokenKind::Invalid, range(begin, offset_), text(begin, offset_));
}

std::optional<Token> Lexer::lexPunctuation(std::uint32_t begin, char first)
{
    switch (first)
    {
    case '(':
        return makeToken(TokenKind::LeftParen, begin);
    case ')':
        return makeToken(TokenKind::RightParen, begin);
    case '{':
        return makeToken(TokenKind::LeftBrace, begin);
    case '}':
        return makeToken(TokenKind::RightBrace, begin);
    case '[':
        return makeToken(TokenKind::LeftBracket, begin);
    case ']':
        return makeToken(TokenKind::RightBracket, begin);
    case ';':
        return makeToken(TokenKind::Semicolon, begin);
    case ',':
        return makeToken(TokenKind::Comma, begin);
    case ':':
        return makeToken(TokenKind::Colon, begin);
    case '?':
        if (match('?'))
        {
            if (match('='))
            {
                return makeToken(TokenKind::QuestionQuestionEqual, begin);
            }
            return makeToken(TokenKind::QuestionQuestion, begin);
        }
        if (match('.'))
        {
            return makeToken(TokenKind::QuestionDot, begin);
        }
        if (match('['))
        {
            return makeToken(TokenKind::QuestionBracket, begin);
        }
        return makeToken(TokenKind::Question, begin);
    case '.':
        if (current() == '.' && peek() == '.')
        {
            advance();
            advance();
            return makeToken(TokenKind::Ellipsis, begin);
        }
        if (match('.'))
        {
            if (match('='))
            {
                return makeToken(TokenKind::DotDotEqual, begin);
            }
            return makeToken(TokenKind::DotDot, begin);
        }
        return makeToken(TokenKind::Dot, begin);
    case '~':
        return makeToken(TokenKind::Tilde, begin);
    default:
        return std::nullopt;
    }
}

std::optional<Token> Lexer::lexArithmeticOperator(std::uint32_t begin, char first)
{
    switch (first)
    {
    case '+':
        if (match('+'))
        {
            return makeToken(TokenKind::PlusPlus, begin);
        }
        if (match('='))
        {
            return makeToken(TokenKind::PlusEqual, begin);
        }
        return makeToken(TokenKind::Plus, begin);

    case '-':
        if (match('-'))
        {
            return makeToken(TokenKind::MinusMinus, begin);
        }
        if (match('>'))
        {
            return makeToken(TokenKind::Arrow, begin);
        }
        if (match('='))
        {
            return makeToken(TokenKind::MinusEqual, begin);
        }
        return makeToken(TokenKind::Minus, begin);

    case '*':
        if (match('='))
        {
            return makeToken(TokenKind::StarEqual, begin);
        }
        return makeToken(TokenKind::Star, begin);

    case '/':
        if (match('='))
        {
            return makeToken(TokenKind::SlashEqual, begin);
        }
        return makeToken(TokenKind::Slash, begin);

    case '%':
        if (match('='))
        {
            return makeToken(TokenKind::PercentEqual, begin);
        }
        return makeToken(TokenKind::Percent, begin);
    default:
        return std::nullopt;
    }
}

std::optional<Token> Lexer::lexComparisonOperator(std::uint32_t begin, char first)
{
    switch (first)
    {
    case '=':
        if (match('='))
        {
            return makeToken(TokenKind::EqualEqual, begin);
        }
        if (match('>'))
        {
            return makeToken(TokenKind::FatArrow, begin);
        }
        return makeToken(TokenKind::Equal, begin);

    case '!':
        if (match('='))
        {
            return makeToken(TokenKind::BangEqual, begin);
        }
        return makeToken(TokenKind::Bang, begin);

    case '&':
        if (match('&'))
        {
            return makeToken(TokenKind::AmpAmp, begin);
        }
        if (match('='))
        {
            return makeToken(TokenKind::AmpEqual, begin);
        }
        return makeToken(TokenKind::Amp, begin);

    case '|':
        if (match('|'))
        {
            return makeToken(TokenKind::PipePipe, begin);
        }
        if (match('='))
        {
            return makeToken(TokenKind::PipeEqual, begin);
        }
        return makeToken(TokenKind::Pipe, begin);

    case '^':
        if (match('='))
        {
            return makeToken(TokenKind::CaretEqual, begin);
        }
        return makeToken(TokenKind::Caret, begin);

    case '<':
        if (match('<'))
        {
            if (match('='))
            {
                return makeToken(TokenKind::LessLessEqual, begin);
            }
            return makeToken(TokenKind::LessLess, begin);
        }
        if (match('='))
        {
            return makeToken(TokenKind::LessEqual, begin);
        }
        return makeToken(TokenKind::Less, begin);

    case '>':
        if (match('>'))
        {
            if (match('='))
            {
                return makeToken(TokenKind::GreaterGreaterEqual, begin);
            }
            return makeToken(TokenKind::GreaterGreater, begin);
        }
        if (match('='))
        {
            return makeToken(TokenKind::GreaterEqual, begin);
        }
        return makeToken(TokenKind::Greater, begin);

    default:
        return std::nullopt;
    }
}

Token Lexer::lexOperatorOrPunctuation(std::uint32_t begin)
{
    const char first = advance();
    if (std::optional<Token> token = lexPunctuation(begin, first))
    {
        return std::move(*token);
    }
    if (std::optional<Token> token = lexArithmeticOperator(begin, first))
    {
        return std::move(*token);
    }
    if (std::optional<Token> token = lexComparisonOperator(begin, first))
    {
        return std::move(*token);
    }
    reportInvalid(begin, offset_, "unexpected character in source");
    return Token(TokenKind::Invalid, range(begin, offset_), text(begin, offset_));
}

Token Lexer::makeToken(TokenKind kind, std::uint32_t begin) const
{
    return Token(kind, range(begin, offset_), text(begin, offset_));
}

bool Lexer::decodeEscape(std::string& output, std::uint32_t literalBegin)
{
    // NS304-T10: `\uXXXX` / `\UXXXXXXXX` codifican un scalar value Unicode como UTF-8.
    if (current() == 'u' || current() == 'U')
    {
        const std::size_t digitCount = current() == 'u' ? 4U : 8U;
        advance();
        std::uint32_t codePoint = 0;
        if (!decodeUnicodeCodePoint(codePoint, literalBegin, digitCount))
        {
            return false;
        }
        if (codePoint < 0x80)
        {
            output.push_back(static_cast<char>(codePoint));
        }
        else if (codePoint < 0x800)
        {
            output.push_back(static_cast<char>(0xC0 | (codePoint >> 6)));
            output.push_back(static_cast<char>(0x80 | (codePoint & 0x3F)));
        }
        else if (codePoint < 0x10000)
        {
            output.push_back(static_cast<char>(0xE0 | (codePoint >> 12)));
            output.push_back(static_cast<char>(0x80 | ((codePoint >> 6) & 0x3F)));
            output.push_back(static_cast<char>(0x80 | (codePoint & 0x3F)));
        }
        else
        {
            output.push_back(static_cast<char>(0xF0 | (codePoint >> 18)));
            output.push_back(static_cast<char>(0x80 | ((codePoint >> 12) & 0x3F)));
            output.push_back(static_cast<char>(0x80 | ((codePoint >> 6) & 0x3F)));
            output.push_back(static_cast<char>(0x80 | (codePoint & 0x3F)));
        }
        return true;
    }

    std::uint8_t value = 0;
    if (!decodeEscapeByte(value, literalBegin))
    {
        return false;
    }

    output.push_back(static_cast<char>(value));
    return true;
}

bool Lexer::decodeEscapeByte(std::uint8_t& output, std::uint32_t literalBegin)
{
    if (isAtEnd())
    {
        return false;
    }

    const char escape = advance();
    switch (escape)
    {
    case '0':
        output = 0;
        return true;
    case 'a':
        output = 7;
        return true;
    case 'b':
        output = 8;
        return true;
    case 'e':
        output = 27;
        return true; // ESC (C# 14 `\e`), NS304-T10-F08
    case 'f':
        output = 12;
        return true;
    case 'n':
        output = 10;
        return true;
    case 'r':
        output = 13;
        return true;
    case 't':
        output = 9;
        return true;
    case 'v':
        output = 11;
        return true;
    case '\\':
        output = '\\';
        return true;
    case '\'':
        output = '\'';
        return true;
    case '"':
        output = '"';
        return true;
    case 'x':
    {
        if (!isHexDigit(current()) || !isHexDigit(peek()))
        {
            diagnostics_.report(diagnostics::DiagnosticId::InvalidEscapeSequence,
                                diagnostics::DiagnosticSeverity::Error, location(literalBegin),
                                "\\x escape requires exactly two hexadecimal digits");
            return false;
        }

        const int high = hexValue(advance());
        const int low = hexValue(advance());
        output = static_cast<std::uint8_t>((high << 4) | low);
        return true;
    }
    case 'u':
    case 'U':
    {
        const std::size_t digitCount = escape == 'u' ? 4U : 8U;
        std::uint32_t codePoint = 0;
        if (!decodeUnicodeCodePoint(codePoint, literalBegin, digitCount))
        {
            return false;
        }
        if (codePoint > 0x7F)
        {
            diagnostics_.report(diagnostics::DiagnosticId::InvalidEscapeSequence,
                                diagnostics::DiagnosticSeverity::Error, location(literalBegin),
                                "char literal Unicode escape must fit one ASCII byte (<= 0x7F)");
            return false;
        }
        output = static_cast<std::uint8_t>(codePoint);
        return true;
    }
    default:
        diagnostics_.report(diagnostics::DiagnosticId::InvalidEscapeSequence, diagnostics::DiagnosticSeverity::Error,
                            range(offset_ - 1, offset_), "unsupported escape sequence");
        return false;
    }
}

bool Lexer::decodeUnicodeCodePoint(std::uint32_t& output, std::uint32_t literalBegin, std::size_t digitCount)
{
    output = 0;
    for (std::size_t index = 0; index < digitCount; ++index)
    {
        if (isAtEnd() || !isHexDigit(current()))
        {
            diagnostics_.report(diagnostics::DiagnosticId::InvalidEscapeSequence,
                                diagnostics::DiagnosticSeverity::Error, location(literalBegin),
                                "\\u/\\U escape requires exactly " + std::to_string(digitCount) +
                                    " hexadecimal digits");
            return false;
        }
        output = (output << 4) | static_cast<std::uint32_t>(hexValue(advance()));
    }
    if (output > 0x10FFFF || (output >= 0xD800 && output <= 0xDFFF))
    {
        diagnostics_.report(diagnostics::DiagnosticId::InvalidEscapeSequence, diagnostics::DiagnosticSeverity::Error,
                            location(literalBegin),
                            "Unicode escape must be a scalar value (not a surrogate and <= U+10FFFF)");
        return false;
    }
    return true;
}

void Lexer::reportInvalid(std::uint32_t begin, std::uint32_t end, std::string message, diagnostics::DiagnosticId id)
{
    diagnostics_.report(id, diagnostics::DiagnosticSeverity::Error, range(begin, end), std::move(message));
}
} // namespace nativesharp::lexer
