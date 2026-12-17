#include "nativesharp/Interop/CppInteropProjectCache.h"
#include "nativesharp/Interop/CppIncrementalTemplateCache.h"
#include "nativesharp/Interop/CppInteropSession.h"
#include "../../Basic/PhaseCounters.h"
#include "nativesharp/Basic/DiagnosticTrace.h"

#include <algorithm>
#include <atomic>
#include <cctype>
#include <cstdlib>
#include <fstream>
#include <list>
#include <map>
#include <mutex>
#include <sstream>
#include <unordered_map>
#include <utility>
#include <variant>

#ifdef _WIN32
#ifndef WIN32_LEAN_AND_MEAN
#define WIN32_LEAN_AND_MEAN
#endif
#ifndef NOMINMAX
#define NOMINMAX
#endif
#include <windows.h>
#include <process.h>
#else
#include <unistd.h>
#endif

namespace nativesharp::interop
{
namespace
{
std::atomic<std::uint64_t> gCacheTempOrdinal{0};

std::uint64_t currentProcessId() noexcept
{
#ifdef _WIN32
    return static_cast<std::uint64_t>(_getpid());
#else
    return static_cast<std::uint64_t>(getpid());
#endif
}

std::string pathToUtf8String(const std::filesystem::path& path)
{
    const auto u8 = path.generic_u8string();
    return std::string(reinterpret_cast<const char*>(u8.data()), u8.size());
}

std::string normalizePathKey(const std::filesystem::path& path)
{
    std::string text = pathToUtf8String(path.lexically_normal());
#ifdef _WIN32
    for (char& ch : text)
    {
        ch = static_cast<char>(std::tolower(static_cast<unsigned char>(ch)));
    }
#endif
    return text;
}

bool atomicWriteBytes(const std::filesystem::path& targetPath, const void* data, std::size_t size, std::string& error)
{
    error.clear();
    std::error_code ec;
    if (targetPath.has_parent_path())
    {
        std::filesystem::create_directories(targetPath.parent_path(), ec);
        if (ec)
        {
            error = "failed to create cache directory: " + ec.message();
            return false;
        }
    }
    const auto ordinal = gCacheTempOrdinal.fetch_add(1, std::memory_order_relaxed);
    auto tempPath = targetPath;
    tempPath += ".tmp." + std::to_string(currentProcessId()) + "." + std::to_string(ordinal);
    {
        std::ofstream stream(tempPath, std::ios::binary | std::ios::trunc);
        if (!stream.is_open())
        {
            error = "failed to open temporary cache file for writing";
            return false;
        }
        if (size > 0)
        {
            stream.write(static_cast<const char*>(data), static_cast<std::streamsize>(size));
        }
        stream.flush();
        if (!stream.good())
        {
            stream.close();
            std::filesystem::remove(tempPath, ec);
            error = "failed to write temporary cache file";
            return false;
        }
    }
#ifdef _WIN32
    if (!MoveFileExW(tempPath.c_str(), targetPath.c_str(), MOVEFILE_REPLACE_EXISTING | MOVEFILE_WRITE_THROUGH))
    {
        const DWORD lastErr = GetLastError();
        std::filesystem::remove(tempPath, ec);
        error = "MoveFileExW failed with error " + std::to_string(lastErr);
        return false;
    }
#else
    std::filesystem::rename(tempPath, targetPath, ec);
    if (ec)
    {
        std::filesystem::remove(tempPath, ec);
        error = "failed to commit temporary cache file: " + ec.message();
        return false;
    }
#endif
    return true;
}

std::string sanitizeSegment(std::string_view raw)
{
    std::string out;
    out.reserve(std::min<std::size_t>(raw.size(), 40));
    for (unsigned char ch : raw)
    {
        if (std::isalnum(ch) || ch == '_' || ch == '-' || ch == '.')
        {
            out.push_back(static_cast<char>(ch));
        }
        else if (out.empty() || out.back() != '_')
        {
            out.push_back('_');
        }
        if (out.size() >= 40)
        {
            break;
        }
    }
    while (!out.empty() && (out.back() == '_' || out.back() == '.' || out.back() == '-'))
    {
        out.pop_back();
    }
    while (!out.empty() && (out.front() == '_' || out.front() == '.' || out.front() == '-'))
    {
        out.erase(out.begin());
    }
    if (out.empty())
    {
        out = "library";
    }
    return out;
}

std::string extractFirstIncludeStem(std::string_view contents)
{
    std::size_t pos = 0;
    while (pos < contents.size())
    {
        const std::size_t lineEnd = contents.find('\n', pos);
        const std::string_view line =
            lineEnd == std::string_view::npos ? contents.substr(pos) : contents.substr(pos, lineEnd - pos);
        const std::size_t inc = line.find("#include");
        if (inc != std::string_view::npos)
        {
            const std::size_t openQuote = line.find_first_of("\"<", inc + 8);
            if (openQuote != std::string_view::npos)
            {
                const char closeChar = line[openQuote] == '<' ? '>' : '"';
                const std::size_t closeQuote = line.find(closeChar, openQuote + 1);
                if (closeQuote != std::string_view::npos && closeQuote > openQuote + 1)
                {
                    const std::string_view includePath = line.substr(openQuote + 1, closeQuote - openQuote - 1);
                    const std::filesystem::path p(std::u8string(includePath.begin(), includePath.end()));
                    const auto stem = p.stem().u8string();
                    if (!stem.empty())
                    {
                        return std::string(reinterpret_cast<const char*>(stem.data()), stem.size());
                    }
                }
            }
        }
        if (lineEnd == std::string_view::npos)
        {
            break;
        }
        pos = lineEnd + 1;
    }
    return {};
}

void appendU64(std::vector<std::uint8_t>& out, std::uint64_t value)
{
    for (unsigned i = 0; i < 8; ++i)
    {
        out.push_back(static_cast<std::uint8_t>((value >> (i * 8)) & 0xFFU));
    }
}

void appendStr(std::vector<std::uint8_t>& out, std::string_view text)
{
    appendU64(out, text.size());
    out.insert(out.end(), text.begin(), text.end());
}

// ============================================================================
// Minimal, strict JSON writer & parser for manifest.json
// ============================================================================
std::string jsonEscape(std::string_view text)
{
    std::string out;
    out.reserve(text.size() + 2);
    out.push_back('"');
    for (unsigned char ch : text)
    {
        switch (ch)
        {
        case '"':
            out += "\\\"";
            break;
        case '\\':
            out += "\\\\";
            break;
        case '\b':
            out += "\\b";
            break;
        case '\f':
            out += "\\f";
            break;
        case '\n':
            out += "\\n";
            break;
        case '\r':
            out += "\\r";
            break;
        case '\t':
            out += "\\t";
            break;
        default:
            if (ch < 0x20)
            {
                static constexpr char kHex[] = "0123456789abcdef";
                out += "\\u00";
                out.push_back(kHex[(ch >> 4) & 0xF]);
                out.push_back(kHex[ch & 0xF]);
            }
            else
            {
                out.push_back(static_cast<char>(ch));
            }
            break;
        }
    }
    out.push_back('"');
    return out;
}

struct JsonValue
{
    using Array = std::vector<JsonValue>;
    using Object = std::map<std::string, JsonValue, std::less<>>;
    std::variant<std::nullptr_t, bool, std::uint64_t, std::string, Array, Object> data = nullptr;

    const std::string* asString() const noexcept
    {
        return std::get_if<std::string>(&data);
    }

    const bool* asBool() const noexcept
    {
        return std::get_if<bool>(&data);
    }

    const std::uint64_t* asUint() const noexcept
    {
        return std::get_if<std::uint64_t>(&data);
    }

    const Array* asArray() const noexcept
    {
        return std::get_if<Array>(&data);
    }

    const Object* asObject() const noexcept
    {
        return std::get_if<Object>(&data);
    }
};

class JsonParser final
{
public:
    explicit JsonParser(std::string_view input) noexcept : text_(input)
    {
    }

    bool parse(JsonValue& out, std::string& error)
    {
        skipWs();
        if (!parseValue(out, 0, error))
        {
            return false;
        }
        skipWs();
        if (pos_ != text_.size())
        {
            error = "unexpected trailing characters in JSON";
            return false;
        }
        return true;
    }

private:
    void skipWs() noexcept
    {
        while (pos_ < text_.size())
        {
            const char ch = text_[pos_];
            if (ch == ' ' || ch == '\t' || ch == '\r' || ch == '\n')
            {
                ++pos_;
            }
            else
            {
                break;
            }
        }
    }

    bool parseValue(JsonValue& out, int depth, std::string& error)
    {
        if (depth > 32)
        {
            error = "JSON nesting too deep";
            return false;
        }
        skipWs();
        if (pos_ >= text_.size())
        {
            error = "unexpected end of JSON";
            return false;
        }
        const char ch = text_[pos_];
        if (ch == '{')
        {
            return parseObject(out, depth + 1, error);
        }
        if (ch == '[')
        {
            return parseArray(out, depth + 1, error);
        }
        if (ch == '"')
        {
            std::string s;
            if (!parseString(s, error))
            {
                return false;
            }
            out.data = std::move(s);
            return true;
        }
        if (ch == 't' && text_.substr(pos_, 4) == "true")
        {
            pos_ += 4;
            out.data = true;
            return true;
        }
        if (ch == 'f' && text_.substr(pos_, 5) == "false")
        {
            pos_ += 5;
            out.data = false;
            return true;
        }
        if (ch == 'n' && text_.substr(pos_, 4) == "null")
        {
            pos_ += 4;
            out.data = nullptr;
            return true;
        }
        if (ch >= '0' && ch <= '9')
        {
            return parseUint(out, error);
        }
        error = "invalid JSON token";
        return false;
    }

    bool parseString(std::string& out, std::string& error)
    {
        if (pos_ >= text_.size() || text_[pos_] != '"')
        {
            error = "expected '\"'";
            return false;
        }
        ++pos_;
        out.clear();
        while (pos_ < text_.size())
        {
            const char ch = text_[pos_++];
            if (ch == '"')
            {
                return true;
            }
            if (ch == '\\')
            {
                if (pos_ >= text_.size())
                {
                    error = "unterminated escape";
                    return false;
                }
                const char esc = text_[pos_++];
                switch (esc)
                {
                case '"':
                    out.push_back('"');
                    break;
                case '\\':
                    out.push_back('\\');
                    break;
                case '/':
                    out.push_back('/');
                    break;
                case 'b':
                    out.push_back('\b');
                    break;
                case 'f':
                    out.push_back('\f');
                    break;
                case 'n':
                    out.push_back('\n');
                    break;
                case 'r':
                    out.push_back('\r');
                    break;
                case 't':
                    out.push_back('\t');
                    break;
                case 'u':
                {
                    if (pos_ + 4 > text_.size())
                    {
                        error = "short \\u escape";
                        return false;
                    }
                    unsigned code = 0;
                    for (int i = 0; i < 4; ++i)
                    {
                        const char h = text_[pos_++];
                        code <<= 4;
                        if (h >= '0' && h <= '9')
                        {
                            code |= static_cast<unsigned>(h - '0');
                        }
                        else if (h >= 'a' && h <= 'f')
                        {
                            code |= static_cast<unsigned>(h - 'a' + 10);
                        }
                        else if (h >= 'A' && h <= 'F')
                        {
                            code |= static_cast<unsigned>(h - 'A' + 10);
                        }
                        else
                        {
                            error = "invalid hex in \\u escape";
                            return false;
                        }
                    }
                    if (code < 0x80)
                    {
                        out.push_back(static_cast<char>(code));
                    }
                    else
                    {
                        out.push_back('?');
                    }
                    break;
                }
                default:
                    error = "unknown escape sequence";
                    return false;
                }
            }
            else if (static_cast<unsigned char>(ch) < 0x20)
            {
                error = "unescaped control character in JSON string";
                return false;
            }
            else
            {
                out.push_back(ch);
            }
        }
        error = "unterminated JSON string";
        return false;
    }

    bool parseUint(JsonValue& out, std::string& error)
    {
        std::uint64_t val = 0;
        const std::size_t start = pos_;
        while (pos_ < text_.size() && text_[pos_] >= '0' && text_[pos_] <= '9')
        {
            const std::uint64_t digit = static_cast<std::uint64_t>(text_[pos_] - '0');
            if (val > (UINT64_MAX - digit) / 10)
            {
                error = "integer overflow in JSON";
                return false;
            }
            val = val * 10 + digit;
            ++pos_;
        }
        if (pos_ == start)
        {
            error = "expected integer";
            return false;
        }
        out.data = val;
        return true;
    }

    bool parseArray(JsonValue& out, int depth, std::string& error)
    {
        ++pos_; // '['
        JsonValue::Array arr;
        skipWs();
        if (pos_ < text_.size() && text_[pos_] == ']')
        {
            ++pos_;
            out.data = std::move(arr);
            return true;
        }
        while (true)
        {
            JsonValue elem;
            if (!parseValue(elem, depth, error))
            {
                return false;
            }
            arr.push_back(std::move(elem));
            skipWs();
            if (pos_ >= text_.size())
            {
                error = "unterminated array";
                return false;
            }
            if (text_[pos_] == ']')
            {
                ++pos_;
                out.data = std::move(arr);
                return true;
            }
            if (text_[pos_] != ',')
            {
                error = "expected ',' or ']'";
                return false;
            }
            ++pos_;
        }
    }

    bool parseObject(JsonValue& out, int depth, std::string& error)
    {
        ++pos_; // '{'
        JsonValue::Object obj;
        skipWs();
        if (pos_ < text_.size() && text_[pos_] == '}')
        {
            ++pos_;
            out.data = std::move(obj);
            return true;
        }
        while (true)
        {
            skipWs();
            std::string key;
            if (!parseString(key, error))
            {
                return false;
            }
            skipWs();
            if (pos_ >= text_.size() || text_[pos_] != ':')
            {
                error = "expected ':'";
                return false;
            }
            ++pos_;
            JsonValue val;
            if (!parseValue(val, depth, error))
            {
                return false;
            }
            obj.insert_or_assign(std::move(key), std::move(val));
            skipWs();
            if (pos_ >= text_.size())
            {
                error = "unterminated object";
                return false;
            }
            if (text_[pos_] == '}')
            {
                ++pos_;
                out.data = std::move(obj);
                return true;
            }
            if (text_[pos_] != ',')
            {
                error = "expected ',' or '}'";
                return false;
            }
            ++pos_;
        }
    }

    std::string_view text_;
    std::size_t pos_ = 0;
};

const JsonValue* findField(const JsonValue::Object& obj, std::string_view key) noexcept
{
    const auto it = obj.find(key);
    return it == obj.end() ? nullptr : &it->second;
}

bool readStrField(const JsonValue::Object& obj, std::string_view key, std::string& out)
{
    const auto* v = findField(obj, key);
    if (!v || !v->asString())
    {
        return false;
    }
    out = *v->asString();
    return true;
}

bool readUintField(const JsonValue::Object& obj, std::string_view key, std::uint64_t& out)
{
    const auto* v = findField(obj, key);
    if (!v || !v->asUint())
    {
        return false;
    }
    out = *v->asUint();
    return true;
}

bool readBoolField(const JsonValue::Object& obj, std::string_view key, bool& out)
{
    const auto* v = findField(obj, key);
    if (!v || !v->asBool())
    {
        return false;
    }
    out = *v->asBool();
    return true;
}

std::string serializeManifestJson(const CppInteropLibraryManifest& m)
{
    std::ostringstream os;
    os << "{\n";
    os << "  \"schema\": " << jsonEscape(m.schema) << ",\n";
    os << "  \"identity\": {\n";
    os << "    \"libraryName\": " << jsonEscape(m.identity.libraryName) << ",\n";
    os << "    \"libraryKey\": " << jsonEscape(m.identity.libraryKey) << ",\n";
    os << "    \"optionsHash\": " << jsonEscape(m.identity.optionsHash) << ",\n";
    os << "    \"headersHash\": " << jsonEscape(m.identity.headersHash) << ",\n";
    os << "    \"clangVersion\": " << jsonEscape(m.identity.clangVersion) << ",\n";
    os << "    \"abi\": " << jsonEscape(m.identity.abi) << ",\n";
    os << "    \"compilerRelease\": " << jsonEscape(m.identity.compilerRelease) << "\n";
    os << "  },\n";
    os << "  \"declarations\": {\n";
    os << "    \"indexFile\": " << jsonEscape(m.declarations.indexFile) << ",\n";
    os << "    \"pchFile\": " << jsonEscape(m.declarations.pchFile) << ",\n";
    os << "    \"recordCount\": " << m.declarations.recordCount << ",\n";
    os << "    \"functionCount\": " << m.declarations.functionCount << ",\n";
    os << "    \"enumCount\": " << m.declarations.enumCount << ",\n";
    os << "    \"typeAliasCount\": " << m.declarations.typeAliasCount << ",\n";
    os << "    \"globalCount\": " << m.declarations.globalCount << ",\n";
    os << "    \"macroCount\": " << m.declarations.macroCount << ",\n";
    os << "    \"templateCount\": " << m.declarations.templateCount << "\n";
    os << "  },\n";
    os << "  \"headers\": [";
    for (std::size_t i = 0; i < m.headers.size(); ++i)
    {
        if (i > 0)
        {
            os << ",";
        }
        os << "\n    {\"path\": " << jsonEscape(m.headers[i].path) << ", \"size\": " << m.headers[i].size
           << ", \"sha256\": " << jsonEscape(m.headers[i].sha256) << "}";
    }
    if (!m.headers.empty())
    {
        os << "\n  ";
    }
    os << "],\n";
    os << "  \"specializations\": {\n";
    os << "    \"incrementalFile\": " << jsonEscape(m.incrementalFile) << ",\n";
    os << "    \"entries\": [";
    for (std::size_t i = 0; i < m.specializations.size(); ++i)
    {
        if (i > 0)
        {
            os << ",";
        }
        os << "\n      {\"key\": " << jsonEscape(m.specializations[i].key)
           << ", \"name\": " << jsonEscape(m.specializations[i].name)
           << ", \"instantiated\": " << (m.specializations[i].instantiated ? "true" : "false")
           << ", \"clangUsr\": " << jsonEscape(m.specializations[i].clangUsr) << "}";
    }
    if (!m.specializations.empty())
    {
        os << "\n    ";
    }
    os << "]\n";
    os << "  },\n";
    os << "  \"deductions\": [";
    for (std::size_t i = 0; i < m.deductionKeys.size(); ++i)
    {
        if (i > 0)
        {
            os << ",";
        }
        os << "\n    " << jsonEscape(m.deductionKeys[i]);
    }
    if (!m.deductionKeys.empty())
    {
        os << "\n  ";
    }
    os << "],\n";
    os << "  \"objects\": [";
    for (std::size_t i = 0; i < m.objects.size(); ++i)
    {
        if (i > 0)
        {
            os << ",";
        }
        const auto& obj = m.objects[i];
        os << "\n    {\n";
        os << "      \"objectKey\": " << jsonEscape(obj.objectKey) << ",\n";
        os << "      \"kind\": " << jsonEscape(obj.kind) << ",\n";
        os << "      \"headersHash\": " << jsonEscape(obj.headersHash) << ",\n";
        os << "      \"specializationHash\": " << jsonEscape(obj.specializationHash) << ",\n";
        os << "      \"optLevel\": " << jsonEscape(obj.optLevel) << ",\n";
        os << "      \"debugInfo\": " << jsonEscape(obj.debugInfo) << ",\n";
        os << "      \"emittedSymbols\": [";
        for (std::size_t s = 0; s < obj.emittedSymbols.size(); ++s)
        {
            if (s > 0)
            {
                os << ", ";
            }
            os << jsonEscape(obj.emittedSymbols[s]);
        }
        os << "],\n";
        os << "      \"files\": [";
        for (std::size_t f = 0; f < obj.files.size(); ++f)
        {
            if (f > 0)
            {
                os << ",";
            }
            os << "\n        {\"path\": " << jsonEscape(obj.files[f].relativePath)
               << ", \"size\": " << obj.files[f].size << ", \"sha256\": " << jsonEscape(obj.files[f].sha256) << "}";
        }
        if (!obj.files.empty())
        {
            os << "\n      ";
        }
        os << "]\n";
        os << "    }";
    }
    if (!m.objects.empty())
    {
        os << "\n  ";
    }
    os << "]\n";
    os << "}\n";
    return os.str();
}

bool deserializeManifestJson(std::string_view text, const std::filesystem::path& libraryDir,
                             CppInteropLibraryManifest& out, std::string& error)
{
    JsonValue root;
    JsonParser parser(text);
    if (!parser.parse(root, error))
    {
        return false;
    }
    const auto* rootObj = root.asObject();
    if (!rootObj)
    {
        error = "manifest root is not an object";
        return false;
    }

    CppInteropLibraryManifest m;
    if (!readStrField(*rootObj, "schema", m.schema) || m.schema != CppInteropProjectCache::kManifestSchema)
    {
        error = "manifest schema mismatch";
        return false;
    }

    const auto* idVal = findField(*rootObj, "identity");
    if (!idVal || !idVal->asObject())
    {
        error = "manifest missing identity";
        return false;
    }
    const auto& idObj = *idVal->asObject();
    if (!readStrField(idObj, "libraryName", m.identity.libraryName) ||
        !readStrField(idObj, "libraryKey", m.identity.libraryKey) ||
        !readStrField(idObj, "optionsHash", m.identity.optionsHash) ||
        !readStrField(idObj, "headersHash", m.identity.headersHash) ||
        !readStrField(idObj, "clangVersion", m.identity.clangVersion) || !readStrField(idObj, "abi", m.identity.abi) ||
        !readStrField(idObj, "compilerRelease", m.identity.compilerRelease))
    {
        error = "manifest identity incomplete";
        return false;
    }
    m.identity.libraryDir = libraryDir;

    if (const auto* declVal = findField(*rootObj, "declarations"); declVal && declVal->asObject())
    {
        const auto& d = *declVal->asObject();
        (void)readStrField(d, "indexFile", m.declarations.indexFile);
        (void)readStrField(d, "pchFile", m.declarations.pchFile);
        (void)readUintField(d, "recordCount", m.declarations.recordCount);
        (void)readUintField(d, "functionCount", m.declarations.functionCount);
        (void)readUintField(d, "enumCount", m.declarations.enumCount);
        (void)readUintField(d, "typeAliasCount", m.declarations.typeAliasCount);
        (void)readUintField(d, "globalCount", m.declarations.globalCount);
        (void)readUintField(d, "macroCount", m.declarations.macroCount);
        (void)readUintField(d, "templateCount", m.declarations.templateCount);
    }

    if (const auto* hdrVal = findField(*rootObj, "headers"); hdrVal && hdrVal->asArray())
    {
        for (const auto& item : *hdrVal->asArray())
        {
            const auto* ho = item.asObject();
            if (!ho)
            {
                return false;
            }
            CppInteropHeaderEntry he;
            if (!readStrField(*ho, "path", he.path) || !readUintField(*ho, "size", he.size) ||
                !readStrField(*ho, "sha256", he.sha256))
            {
                return false;
            }
            m.headers.push_back(std::move(he));
        }
    }

    if (const auto* specVal = findField(*rootObj, "specializations"); specVal && specVal->asObject())
    {
        const auto& so = *specVal->asObject();
        (void)readStrField(so, "incrementalFile", m.incrementalFile);
        if (const auto* entriesVal = findField(so, "entries"); entriesVal && entriesVal->asArray())
        {
            for (const auto& item : *entriesVal->asArray())
            {
                const auto* eo = item.asObject();
                if (!eo)
                {
                    return false;
                }
                CppInteropSpecializationRecord rec;
                if (!readStrField(*eo, "key", rec.key) || !readStrField(*eo, "name", rec.name) ||
                    !readBoolField(*eo, "instantiated", rec.instantiated) ||
                    !readStrField(*eo, "clangUsr", rec.clangUsr))
                {
                    return false;
                }
                m.specializations.push_back(std::move(rec));
            }
        }
    }

    if (const auto* dedVal = findField(*rootObj, "deductions"); dedVal && dedVal->asArray())
    {
        for (const auto& item : *dedVal->asArray())
        {
            if (!item.asString())
            {
                return false;
            }
            m.deductionKeys.push_back(*item.asString());
        }
    }

    if (const auto* objVal = findField(*rootObj, "objects"); objVal && objVal->asArray())
    {
        for (const auto& item : *objVal->asArray())
        {
            const auto* oo = item.asObject();
            if (!oo)
            {
                return false;
            }
            CppInteropObjectEntry oe;
            if (!readStrField(*oo, "objectKey", oe.objectKey) || !readStrField(*oo, "kind", oe.kind) ||
                !readStrField(*oo, "headersHash", oe.headersHash) ||
                !readStrField(*oo, "specializationHash", oe.specializationHash) ||
                !readStrField(*oo, "optLevel", oe.optLevel) || !readStrField(*oo, "debugInfo", oe.debugInfo))
            {
                return false;
            }
            if (const auto* symsVal = findField(*oo, "emittedSymbols"); symsVal && symsVal->asArray())
            {
                for (const auto& s : *symsVal->asArray())
                {
                    if (!s.asString())
                    {
                        return false;
                    }
                    oe.emittedSymbols.push_back(*s.asString());
                }
            }
            if (const auto* filesVal = findField(*oo, "files"); filesVal && filesVal->asArray())
            {
                for (const auto& f : *filesVal->asArray())
                {
                    const auto* fo = f.asObject();
                    if (!fo)
                    {
                        return false;
                    }
                    CppInteropObjectFileRecord fr;
                    if (!readStrField(*fo, "path", fr.relativePath) || !readUintField(*fo, "size", fr.size) ||
                        !readStrField(*fo, "sha256", fr.sha256))
                    {
                        return false;
                    }
                    oe.files.push_back(std::move(fr));
                }
            }
            m.objects.push_back(std::move(oe));
        }
    }

    out = std::move(m);
    return true;
}

// ============================================================================
// Experimental in-process RAM cache (bounded LRU-style store)
// ============================================================================
struct FileStamp
{
    std::uintmax_t size = 0;
    std::filesystem::file_time_type mtime{};
    bool operator==(const FileStamp& other) const noexcept = default;
};

std::optional<FileStamp> statFile(const std::filesystem::path& path)
{
    std::error_code ec;
    const auto sz = std::filesystem::file_size(path, ec);
    if (ec)
    {
        return std::nullopt;
    }
    const auto mt = std::filesystem::last_write_time(path, ec);
    if (ec)
    {
        return std::nullopt;
    }
    return FileStamp{sz, mt};
}

std::optional<std::string> readEnvVar(const char* name)
{
#ifdef _WIN32
    char* value = nullptr;
    std::size_t len = 0;
    if (_dupenv_s(&value, &len, name) != 0 || value == nullptr)
    {
        return std::nullopt;
    }
    std::string out(value);
    std::free(value);
    return out;
#else
    if (const char* value = std::getenv(name))
    {
        return std::string(value);
    }
    return std::nullopt;
#endif
}

std::size_t ramCacheMaxBytes() noexcept
{
    static const std::size_t limit = []() -> std::size_t
    {
        if (const auto env = readEnvVar("NSC_CPP_RAM_CACHE_MB"))
        {
            const long mb = std::strtol(env->c_str(), nullptr, 10);
            if (mb > 0 && mb <= 4096)
            {
                return static_cast<std::size_t>(mb) * 1024ULL * 1024ULL;
            }
        }
        return 256ULL * 1024ULL * 1024ULL;
    }();
    return limit;
}

struct RamIndexEntry
{
    FileStamp stamp;
    std::vector<std::uint8_t> bytes;
};

struct RamObjectEntry
{
    std::string headersHash;
    std::string specializationHash;
    std::string optLevel;
    std::string debugInfo;
    std::vector<std::string> emittedSymbols;
    std::vector<std::vector<std::uint8_t>> objectBytes;
    std::size_t byteSize = 0;
};

struct RamManifestEntry
{
    FileStamp stamp;
    CppInteropLibraryManifest manifest;
};

class ExperimentalRamStore final
{
public:
    static ExperimentalRamStore& instance()
    {
        static ExperimentalRamStore store;
        return store;
    }

    std::mutex& libraryIoMutex() noexcept
    {
        return libraryIoMutex_;
    }

    std::optional<std::vector<std::uint8_t>> findIndex(const std::string& key, const FileStamp& stamp)
    {
        std::lock_guard lock(mutex_);
        const auto it = indices_.find(key);
        if (it == indices_.end())
        {
            return std::nullopt;
        }
        if (!(it->second.stamp == stamp))
        {
            totalBytes_ -= it->second.bytes.size();
            indices_.erase(it);
            return std::nullopt;
        }
        return it->second.bytes;
    }

    void putIndex(std::string key, FileStamp stamp, std::vector<std::uint8_t> bytes)
    {
        const std::size_t maxBytes = ramCacheMaxBytes();
        if (bytes.size() > maxBytes / 2)
        {
            return;
        }
        std::lock_guard lock(mutex_);
        if (const auto it = indices_.find(key); it != indices_.end())
        {
            totalBytes_ -= it->second.bytes.size();
            indices_.erase(it);
        }
        evictIfNeededLocked(bytes.size());
        totalBytes_ += bytes.size();
        indices_.emplace(std::move(key), RamIndexEntry{stamp, std::move(bytes)});
    }

    std::optional<CppInteropLibraryManifest> findManifest(const std::string& libKey, const FileStamp& stamp)
    {
        std::lock_guard lock(mutex_);
        const auto it = manifests_.find(libKey);
        if (it == manifests_.end())
        {
            return std::nullopt;
        }
        if (!(it->second.stamp == stamp))
        {
            manifests_.erase(it);
            return std::nullopt;
        }
        return it->second.manifest;
    }

    void putManifest(std::string libKey, FileStamp stamp, CppInteropLibraryManifest manifest)
    {
        std::lock_guard lock(mutex_);
        manifests_.insert_or_assign(std::move(libKey), RamManifestEntry{stamp, std::move(manifest)});
    }

    std::optional<CppInteropCachedObjectsResult> findObject(const std::string& libKey, const std::string& objectKey,
                                                            std::string_view headersHash,
                                                            std::string_view specializationHash,
                                                            std::string_view optLevel, std::string_view debugInfo)
    {
        std::lock_guard lock(mutex_);
        const std::string fullKey = libKey + "|" + objectKey;
        const auto it = objects_.find(fullKey);
        if (it == objects_.end())
        {
            return std::nullopt;
        }
        const auto& e = it->second;
        if (e.headersHash != headersHash || e.specializationHash != specializationHash || e.optLevel != optLevel ||
            e.debugInfo != debugInfo)
        {
            totalBytes_ -= e.byteSize;
            objects_.erase(it);
            return std::nullopt;
        }
        return CppInteropCachedObjectsResult{e.emittedSymbols, e.objectBytes, true};
    }

    void putObject(const std::string& libKey, const std::string& objectKey, RamObjectEntry entry)
    {
        const std::size_t maxBytes = ramCacheMaxBytes();
        if (entry.byteSize > maxBytes / 2)
        {
            return;
        }
        std::lock_guard lock(mutex_);
        const std::string fullKey = libKey + "|" + objectKey;
        if (const auto it = objects_.find(fullKey); it != objects_.end())
        {
            totalBytes_ -= it->second.byteSize;
            objects_.erase(it);
        }
        evictIfNeededLocked(entry.byteSize);
        totalBytes_ += entry.byteSize;
        objects_.emplace(fullKey, std::move(entry));
    }

    void invalidateLibrary(const std::string& libKey)
    {
        std::lock_guard lock(mutex_);
        manifests_.erase(libKey);
        const std::string prefix = libKey + "|";
        for (auto it = objects_.begin(); it != objects_.end();)
        {
            if (it->first.starts_with(prefix))
            {
                totalBytes_ -= it->second.byteSize;
                it = objects_.erase(it);
            }
            else
            {
                ++it;
            }
        }
        const std::string idxPrefix = libKey + "/";
        for (auto it = indices_.begin(); it != indices_.end();)
        {
            if (it->first.starts_with(idxPrefix))
            {
                totalBytes_ -= it->second.bytes.size();
                it = indices_.erase(it);
            }
            else
            {
                ++it;
            }
        }
    }

private:
    void evictIfNeededLocked(std::size_t incoming)
    {
        const std::size_t maxBytes = ramCacheMaxBytes();
        while (totalBytes_ + incoming > maxBytes && !objects_.empty())
        {
            auto it = objects_.begin();
            totalBytes_ -= it->second.byteSize;
            objects_.erase(it);
        }
        while (totalBytes_ + incoming > maxBytes && !indices_.empty())
        {
            auto it = indices_.begin();
            totalBytes_ -= it->second.bytes.size();
            indices_.erase(it);
        }
    }

    std::mutex mutex_;
    std::mutex libraryIoMutex_;
    std::size_t totalBytes_ = 0;
    std::unordered_map<std::string, RamIndexEntry> indices_;
    std::unordered_map<std::string, RamManifestEntry> manifests_;
    std::unordered_map<std::string, RamObjectEntry> objects_;
};

void populateIncrementalSections(CppInteropLibraryManifest& manifest, const CppIncrementalTemplateCache& incremental)
{
    manifest.specializations.clear();
    manifest.deductionKeys.clear();
    for (const auto& [key, inst] : incremental.instantiations())
    {
        manifest.specializations.push_back(
            CppInteropSpecializationRecord{key, inst.name, inst.instantiated, inst.clangUsr.value_or(std::string{})});
    }
    std::sort(manifest.specializations.begin(), manifest.specializations.end(),
              [](const auto& a, const auto& b)
              {
                  return a.key < b.key;
              });

    for (const auto& [expr, _] : incremental.integerConstExprs())
    {
        manifest.deductionKeys.push_back("intconst:" + expr);
    }
    for (const auto& [macroName, _] : incremental.objectMacroConstants())
    {
        manifest.deductionKeys.push_back("macroconst:" + macroName);
    }
    std::sort(manifest.deductionKeys.begin(), manifest.deductionKeys.end());
}
} // namespace

bool CppInteropProjectCache::ramCacheEnabled() noexcept
{
    static const bool enabled = []() -> bool
    {
        if (const auto env = readEnvVar("NSC_CPP_RAM_CACHE"))
        {
            const std::string_view v(*env);
            if (v == "0" || v == "false" || v == "off" || v == "OFF")
            {
                return false;
            }
        }
        return true;
    }();
    return enabled;
}

std::string CppInteropProjectCache::deriveLibraryName(const CppSessionOptions& options)
{
    std::string raw;
    if (const auto* file = std::get_if<CppFileInput>(&options.input))
    {
        const auto stem = file->path.stem().u8string();
        raw.assign(reinterpret_cast<const char*>(stem.data()), stem.size());
    }
    else if (const auto* buffer = std::get_if<CppBufferInput>(&options.input))
    {
        const auto stem = buffer->virtualPath.stem().u8string();
        std::string stemStr(reinterpret_cast<const char*>(stem.data()), stem.size());
        if (!stemStr.empty() && !stemStr.starts_with("__nsc_"))
        {
            raw = std::move(stemStr);
        }
        else
        {
            raw = extractFirstIncludeStem(buffer->contents);
            if (raw.empty() && buffer->virtualPath.has_parent_path())
            {
                const auto parent = buffer->virtualPath.parent_path().filename().u8string();
                raw.assign(reinterpret_cast<const char*>(parent.data()), parent.size());
            }
        }
    }
    return sanitizeSegment(raw);
}

std::string CppInteropProjectCache::computeAbiString(const CppSessionOptions& options)
{
    std::string abi;
    abi.reserve(96);
    abi += options.targetTriple;
    abi += "|cpu=";
    abi += options.targetCpu.empty() ? "baseline" : options.targetCpu;
    abi += "|lang=";
    abi += (options.language == CppLanguageMode::C ? "c" : "cpp");
    abi += "|std=";
    abi += options.languageStandard.empty() ? "default" : options.languageStandard;
    abi += "|vol=";
    abi += (options.volatileMode == CppVolatileMode::Microsoft
                ? "ms"
                : (options.volatileMode == CppVolatileMode::Iso ? "iso" : "default"));
    abi += "|rtti=";
    abi += (options.rtti ? "1" : "0");
    abi += "|exc=";
    abi += (options.exceptions ? "1" : "0");
    return abi;
}

std::filesystem::path CppInteropProjectCache::libraryDirectoryFor(const std::filesystem::path& cppInteropRoot,
                                                                  const CppSessionOptions& options,
                                                                  std::string_view libraryKey)
{
    const std::string name = deriveLibraryName(options);
    const std::string_view shortKey = libraryKey.size() >= 8 ? libraryKey.substr(0, 8) : libraryKey;
    return cppInteropRoot / (name + "-" + std::string(shortKey));
}

CppInteropLibraryIdentity
CppInteropProjectCache::makeLibraryIdentity(const std::filesystem::path& cppInteropRoot,
                                            const CppSessionOptions& options, std::string_view libraryKey,
                                            std::string_view optionsHash, std::string_view headersHash,
                                            std::string_view clangVersion, std::string_view compilerRelease)
{
    CppInteropLibraryIdentity id;
    id.libraryName = deriveLibraryName(options);
    id.libraryKey = std::string(libraryKey);
    id.optionsHash = std::string(optionsHash);
    id.headersHash = std::string(headersHash);
    id.clangVersion = std::string(clangVersion);
    id.abi = computeAbiString(options);
    id.compilerRelease = std::string(compilerRelease);
    if (!cppInteropRoot.empty())
    {
        id.libraryDir = libraryDirectoryFor(cppInteropRoot, options, libraryKey);
    }
    return id;
}

std::string CppInteropProjectCache::computeSpecializationHash(const CppInteropSession& session, std::string_view kind,
                                                              std::string_view requestDigest)
{
    std::vector<std::uint8_t> bytes;
    bytes.reserve(256);
    appendStr(bytes, "NativeSharp.CppInteropSpecializationHash");
    appendStr(bytes, kind);
    appendStr(bytes, requestDigest);
    // Include NativeSharp mirror struct layouts so any field/alignment change in an .ns struct
    // passed as a C++ template argument automatically invalidates only the affected objects.
    auto layouts = session.nativeStructLayoutsSnapshot();
    std::sort(layouts.begin(), layouts.end(),
              [](const CppNativeStructLayout& a, const CppNativeStructLayout& b)
              {
                  if (a.moduleName != b.moduleName)
                  {
                      return a.moduleName < b.moduleName;
                  }
                  if (a.namespaceSegments != b.namespaceSegments)
                  {
                      return a.namespaceSegments < b.namespaceSegments;
                  }
                  return a.name < b.name;
              });
    appendU64(bytes, layouts.size());
    for (const auto& layout : layouts)
    {
        appendStr(bytes, layout.moduleName);
        appendU64(bytes, layout.namespaceSegments.size());
        for (const auto& seg : layout.namespaceSegments)
        {
            appendStr(bytes, seg);
        }
        appendStr(bytes, layout.name);
        appendU64(bytes, layout.sizeBytes);
        appendU64(bytes, layout.alignmentBytes);
        appendU64(bytes, layout.fieldOffsets.size());
        for (const auto off : layout.fieldOffsets)
        {
            appendU64(bytes, off);
        }
        appendU64(bytes, layout.methodSymbols.size());
        for (const auto& [mName, paramCount, sym, fileId, offset] : layout.methodSymbols)
        {
            appendStr(bytes, mName);
            appendU64(bytes, paramCount);
            appendStr(bytes, sym);
            appendU64(bytes, fileId);
            appendU64(bytes, offset);
        }
    }
    return basic::sha256Hex(basic::sha256(bytes));
}

std::string CppInteropProjectCache::computeObjectKey(const CppInteropLibraryIdentity& identity, std::string_view kind,
                                                     std::string_view specializationHash, std::string_view optLevel,
                                                     std::string_view debugInfo)
{
    std::vector<std::uint8_t> bytes;
    bytes.reserve(512);
    appendStr(bytes, "NativeSharp.CppInteropObjectKey");
    appendStr(bytes, identity.compilerRelease);
    appendStr(bytes, identity.clangVersion);
    appendStr(bytes, identity.abi);
    appendStr(bytes, identity.libraryKey);
    appendStr(bytes, identity.optionsHash);
    appendStr(bytes, identity.headersHash);
    appendStr(bytes, kind);
    appendStr(bytes, specializationHash);
    appendStr(bytes, optLevel);
    appendStr(bytes, debugInfo);
    return basic::sha256Hex(basic::sha256(bytes));
}

bool CppInteropProjectCache::readFileBytes(const std::filesystem::path& path, std::vector<std::uint8_t>& out,
                                           std::string& error)
{
    out.clear();
    error.clear();
    std::ifstream stream(path, std::ios::binary | std::ios::ate);
    if (!stream.is_open())
    {
        error = "failed to open file for reading";
        return false;
    }
    const auto endPos = stream.tellg();
    if (endPos < 0)
    {
        error = "failed to determine file size";
        return false;
    }
    out.resize(static_cast<std::size_t>(endPos));
    stream.seekg(0, std::ios::beg);
    if (!out.empty())
    {
        stream.read(reinterpret_cast<char*>(out.data()), static_cast<std::streamsize>(out.size()));
        if (!stream.good())
        {
            out.clear();
            error = "failed to read full file contents";
            return false;
        }
    }
    return true;
}

bool CppInteropProjectCache::writeFileBytes(const std::filesystem::path& path, const std::vector<std::uint8_t>& bytes,
                                            std::string& error)
{
    error.clear();
    std::error_code ec;
    if (path.has_parent_path())
    {
        std::filesystem::create_directories(path.parent_path(), ec);
        if (ec)
        {
            error = "failed to create output directory: " + ec.message();
            return false;
        }
    }
    std::ofstream stream(path, std::ios::binary | std::ios::trunc);
    if (!stream.is_open())
    {
        error = "failed to open output file for writing";
        return false;
    }
    if (!bytes.empty())
    {
        stream.write(reinterpret_cast<const char*>(bytes.data()), static_cast<std::streamsize>(bytes.size()));
    }
    stream.flush();
    if (!stream.good())
    {
        error = "failed to write output file";
        return false;
    }
    return true;
}

std::optional<std::vector<std::uint8_t>> CppInteropProjectCache::loadIndexBytes(const std::filesystem::path& indexPath)
{
    const auto stamp = statFile(indexPath);
    if (!stamp)
    {
        return std::nullopt;
    }
    const std::string key = normalizePathKey(indexPath);
    if (ramCacheEnabled())
    {
        if (auto cached = ExperimentalRamStore::instance().findIndex(key, *stamp))
        {
            basic::PhaseCounters::add("cpp.interop-cache.ram-hit");
            return cached;
        }
    }
    std::vector<std::uint8_t> bytes;
    std::string readErr;
    if (!readFileBytes(indexPath, bytes, readErr))
    {
        return std::nullopt;
    }
    if (ramCacheEnabled())
    {
        ExperimentalRamStore::instance().putIndex(key, *stamp, bytes);
    }
    basic::PhaseCounters::add("cpp.interop-cache.disk-hit");
    return bytes;
}

void CppInteropProjectCache::putIndexBytes(const std::filesystem::path& indexPath, std::vector<std::uint8_t> bytes)
{
    if (!ramCacheEnabled())
    {
        return;
    }
    if (const auto stamp = statFile(indexPath))
    {
        ExperimentalRamStore::instance().putIndex(normalizePathKey(indexPath), *stamp, std::move(bytes));
    }
}

void CppInteropProjectCache::invalidateLibraryInRam(const std::filesystem::path& libraryDir)
{
    if (libraryDir.empty())
    {
        return;
    }
    ExperimentalRamStore::instance().invalidateLibrary(normalizePathKey(libraryDir));
}

bool CppInteropProjectCache::loadManifest(const std::filesystem::path& libraryDir, CppInteropLibraryManifest& out,
                                          std::string& error)
{
    error.clear();
    if (libraryDir.empty())
    {
        error = "library cache directory is empty";
        return false;
    }
    const auto manifestPath = libraryDir / std::string(kManifestFileName);
    const auto stamp = statFile(manifestPath);
    if (!stamp)
    {
        error = "manifest not found";
        return false;
    }
    const std::string libKey = normalizePathKey(libraryDir);
    if (ramCacheEnabled())
    {
        if (auto cached = ExperimentalRamStore::instance().findManifest(libKey, *stamp))
        {
            out = std::move(*cached);
            return true;
        }
    }
    std::vector<std::uint8_t> bytes;
    if (!readFileBytes(manifestPath, bytes, error))
    {
        return false;
    }
    const std::string_view text(reinterpret_cast<const char*>(bytes.data()), bytes.size());
    if (!deserializeManifestJson(text, libraryDir, out, error))
    {
        return false;
    }
    if (ramCacheEnabled())
    {
        ExperimentalRamStore::instance().putManifest(libKey, *stamp, out);
    }
    return true;
}

bool CppInteropProjectCache::saveManifestAtomic(const std::filesystem::path& libraryDir,
                                                const CppInteropLibraryManifest& manifest, std::string& error)
{
    error.clear();
    if (libraryDir.empty())
    {
        error = "library cache directory is empty";
        return false;
    }
    const auto manifestPath = libraryDir / std::string(kManifestFileName);
    const std::string json = serializeManifestJson(manifest);
    if (!atomicWriteBytes(manifestPath, json.data(), json.size(), error))
    {
        return false;
    }
    if (ramCacheEnabled())
    {
        if (const auto stamp = statFile(manifestPath))
        {
            ExperimentalRamStore::instance().putManifest(normalizePathKey(libraryDir), *stamp, manifest);
        }
    }
    return true;
}

void CppInteropProjectCache::syncLibraryManifest(const CppInteropLibraryIdentity& identity,
                                                 const std::vector<CppSourceFileContent>& headers,
                                                 const CppInteropDeclarationSummary& declarations,
                                                 const CppIncrementalTemplateCache* incremental)
{
    if (identity.libraryDir.empty())
    {
        return;
    }
    std::lock_guard ioLock(ExperimentalRamStore::instance().libraryIoMutex());

    CppInteropLibraryManifest existing;
    std::string loadErr;
    const bool hadExisting = loadManifest(identity.libraryDir, existing, loadErr);

    CppInteropLibraryManifest updated;
    updated.schema = std::string(kManifestSchema);
    updated.identity = identity;
    updated.declarations = declarations;
    updated.incrementalFile = std::string(kSpecializationsFileName);
    updated.headers.reserve(headers.size());
    for (const auto& h : headers)
    {
        updated.headers.push_back(CppInteropHeaderEntry{pathToUtf8String(h.path), static_cast<std::uint64_t>(h.size),
                                                        basic::sha256Hex(h.digest)});
    }

    bool identityChanged = false;
    if (hadExisting)
    {
        if (!existing.identity.matches(identity))
        {
            identityChanged = true;
            basic::PhaseCounters::add("cpp.interop-cache.invalidated-headers");
            invalidateLibraryInRam(identity.libraryDir);

            // Granular invalidation: remove stale object files and stale PCH files ONLY in this library folder.
            std::error_code ec;
            for (const auto& obj : existing.objects)
            {
                if (obj.headersHash != identity.headersHash)
                {
                    basic::PhaseCounters::add("cpp.interop-cache.invalidated-objects");
                    for (const auto& f : obj.files)
                    {
                        std::filesystem::remove(identity.libraryDir / f.relativePath, ec);
                    }
                }
            }
            if (!existing.declarations.pchFile.empty() && existing.declarations.pchFile != declarations.pchFile)
            {
                std::filesystem::remove(identity.libraryDir / existing.declarations.pchFile, ec);
            }
            basic::DiagnosticTrace::write(basic::DiagnosticTrace::Channel::Session,
                                          "cpp-interop-cache invalidate library=" + identity.libraryName +
                                              " oldHeaders=" + existing.identity.headersHash.substr(0, 12) +
                                              " newHeaders=" + identity.headersHash.substr(0, 12));
        }
        else
        {
            // Preserve valid objects and previously recorded specializations/deductions when headers are unchanged.
            updated.objects = std::move(existing.objects);
            if (!incremental)
            {
                updated.specializations = std::move(existing.specializations);
                updated.deductionKeys = std::move(existing.deductionKeys);
            }
        }
    }

    if (incremental)
    {
        populateIncrementalSections(updated, *incremental);
    }

    // Avoid rewriting identical manifest on warm no-op hit unless something changed.
    if (hadExisting && !identityChanged && existing.declarations.pchFile == updated.declarations.pchFile &&
        existing.declarations.recordCount == updated.declarations.recordCount &&
        existing.declarations.functionCount == updated.declarations.functionCount &&
        existing.headers.size() == updated.headers.size() && !incremental)
    {
        return;
    }

    std::string saveErr;
    (void)saveManifestAtomic(identity.libraryDir, updated, saveErr);
}

void CppInteropProjectCache::updateManifestIncremental(const CppInteropLibraryIdentity& identity,
                                                       const CppIncrementalTemplateCache& incremental)
{
    if (identity.libraryDir.empty())
    {
        return;
    }
    std::lock_guard ioLock(ExperimentalRamStore::instance().libraryIoMutex());

    CppInteropLibraryManifest manifest;
    std::string loadErr;
    if (!loadManifest(identity.libraryDir, manifest, loadErr) || !manifest.identity.matches(identity))
    {
        manifest = CppInteropLibraryManifest{};
        manifest.schema = std::string(kManifestSchema);
        manifest.identity = identity;
    }
    populateIncrementalSections(manifest, incremental);
    std::string saveErr;
    (void)saveManifestAtomic(identity.libraryDir, manifest, saveErr);
}

std::optional<CppInteropCachedObjectsResult>
CppInteropProjectCache::lookupObjects(const CppInteropLibraryIdentity& identity, std::string_view kind,
                                      std::string_view specializationHash, std::string_view optLevel,
                                      std::string_view debugInfo)
{
    if (identity.libraryDir.empty() || identity.headersHash.empty())
    {
        return std::nullopt;
    }

    const std::string objectKey = computeObjectKey(identity, kind, specializationHash, optLevel, debugInfo);
    const std::string libKey = normalizePathKey(identity.libraryDir);

    if (ramCacheEnabled())
    {
        if (auto ramHit = ExperimentalRamStore::instance().findObject(libKey, objectKey, identity.headersHash,
                                                                      specializationHash, optLevel, debugInfo))
        {
            basic::PhaseCounters::add("cpp.interop-cache.ram-hit");
            return ramHit;
        }
    }

    CppInteropLibraryManifest manifest;
    std::string loadErr;
    {
        std::lock_guard ioLock(ExperimentalRamStore::instance().libraryIoMutex());
        if (!loadManifest(identity.libraryDir, manifest, loadErr))
        {
            if (loadErr != "manifest not found")
            {
                basic::PhaseCounters::add("cpp.interop-cache.fallback");
            }
            basic::PhaseCounters::add("cpp.interop-cache.miss");
            return std::nullopt;
        }
    }

    if (!manifest.identity.matches(identity))
    {
        basic::PhaseCounters::add("cpp.interop-cache.miss");
        return std::nullopt;
    }

    const auto it = std::find_if(manifest.objects.begin(), manifest.objects.end(),
                                 [&](const CppInteropObjectEntry& entry)
                                 {
                                     return entry.objectKey == objectKey;
                                 });
    if (it == manifest.objects.end())
    {
        basic::PhaseCounters::add("cpp.interop-cache.miss");
        return std::nullopt;
    }

    const auto& entry = *it;
    if (entry.kind != kind || entry.headersHash != identity.headersHash ||
        entry.specializationHash != specializationHash || entry.optLevel != optLevel || entry.debugInfo != debugInfo)
    {
        basic::PhaseCounters::add("cpp.interop-cache.fallback");
        basic::PhaseCounters::add("cpp.interop-cache.miss");
        return std::nullopt;
    }

    std::vector<std::vector<std::uint8_t>> loadedObjects;
    loadedObjects.reserve(entry.files.size());
    std::size_t totalBytes = 0;
    for (const auto& f : entry.files)
    {
        const auto objPath = identity.libraryDir / f.relativePath;
        std::vector<std::uint8_t> bytes;
        std::string readErr;
        if (!readFileBytes(objPath, bytes, readErr))
        {
            basic::PhaseCounters::add("cpp.interop-cache.fallback");
            basic::PhaseCounters::add("cpp.interop-cache.miss");
            return std::nullopt;
        }
        if (bytes.size() != f.size || basic::sha256Hex(basic::sha256(bytes)) != f.sha256)
        {
            basic::PhaseCounters::add("cpp.interop-cache.fallback");
            basic::PhaseCounters::add("cpp.interop-cache.miss");
            return std::nullopt;
        }
        totalBytes += bytes.size();
        loadedObjects.push_back(std::move(bytes));
    }

    if (ramCacheEnabled())
    {
        ExperimentalRamStore::instance().putObject(libKey, objectKey,
                                                   RamObjectEntry{identity.headersHash, std::string(specializationHash),
                                                                  std::string(optLevel), std::string(debugInfo),
                                                                  entry.emittedSymbols, loadedObjects, totalBytes});
    }

    basic::PhaseCounters::add("cpp.interop-cache.disk-hit");
    return CppInteropCachedObjectsResult{entry.emittedSymbols, std::move(loadedObjects), false};
}

bool CppInteropProjectCache::storeObjects(const CppInteropLibraryIdentity& identity, std::string_view kind,
                                          std::string_view specializationHash, std::string_view optLevel,
                                          std::string_view debugInfo, std::vector<std::string> emittedSymbols,
                                          std::vector<std::vector<std::uint8_t>> objectBytes, std::string& error)
{
    error.clear();
    if (identity.libraryDir.empty() || identity.headersHash.empty())
    {
        error = "library cache identity is incomplete";
        return false;
    }

    const std::string objectKey = computeObjectKey(identity, kind, specializationHash, optLevel, debugInfo);
    const std::string shortKey = objectKey.substr(0, 16);
    const std::string safeKind = sanitizeSegment(kind);

    CppInteropObjectEntry entry;
    entry.objectKey = objectKey;
    entry.kind = std::string(kind);
    entry.headersHash = identity.headersHash;
    entry.specializationHash = std::string(specializationHash);
    entry.optLevel = std::string(optLevel);
    entry.debugInfo = std::string(debugInfo);
    entry.emittedSymbols = emittedSymbols;

    std::size_t totalBytes = 0;
    for (std::size_t i = 0; i < objectBytes.size(); ++i)
    {
        const std::string relPath = "objects/" + safeKind + "-" + shortKey + "-" + std::to_string(i) + ".obj";
        const auto absPath = identity.libraryDir / relPath;
        if (!atomicWriteBytes(absPath, objectBytes[i].data(), objectBytes[i].size(), error))
        {
            return false;
        }
        totalBytes += objectBytes[i].size();
        entry.files.push_back(CppInteropObjectFileRecord{relPath, static_cast<std::uint64_t>(objectBytes[i].size()),
                                                         basic::sha256Hex(basic::sha256(objectBytes[i]))});
    }

    {
        std::lock_guard ioLock(ExperimentalRamStore::instance().libraryIoMutex());
        CppInteropLibraryManifest manifest;
        std::string loadErr;
        if (!loadManifest(identity.libraryDir, manifest, loadErr) || !manifest.identity.matches(identity))
        {
            manifest = CppInteropLibraryManifest{};
            manifest.schema = std::string(kManifestSchema);
            manifest.identity = identity;
        }

        // Replace existing entry with same objectKey, and prune any objects with mismatched headersHash.
        std::erase_if(manifest.objects,
                      [&](const CppInteropObjectEntry& existing)
                      {
                          return existing.objectKey == objectKey || existing.headersHash != identity.headersHash;
                      });
        manifest.objects.push_back(std::move(entry));
        std::sort(manifest.objects.begin(), manifest.objects.end(),
                  [](const auto& a, const auto& b)
                  {
                      return a.objectKey < b.objectKey;
                  });

        if (!saveManifestAtomic(identity.libraryDir, manifest, error))
        {
            return false;
        }
    }

    if (ramCacheEnabled())
    {
        ExperimentalRamStore::instance().putObject(
            normalizePathKey(identity.libraryDir), objectKey,
            RamObjectEntry{identity.headersHash, std::string(specializationHash), std::string(optLevel),
                           std::string(debugInfo), std::move(emittedSymbols), std::move(objectBytes), totalBytes});
    }

    basic::PhaseCounters::add("cpp.interop-cache.store");
    return true;
}
} // namespace nativesharp::interop
