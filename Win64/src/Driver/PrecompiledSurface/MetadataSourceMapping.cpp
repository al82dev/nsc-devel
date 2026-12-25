#include "../Internal/DriverInternal.h"
#include "nativesharp/Language/CallableSemantics.h"
#include "../../Interop/Internal/CppCRecordMetadataCodec.h"
#include "../../Interop/Internal/LibraryMetadataCodecSupport.h"
#include "nativesharp/Frontend/ProjectTypeConversion.h"
#include "nativesharp/Language/AbiSemantics.h"
#include "nativesharp/Language/CoroutineSemantics.h"

namespace nativesharp::driver
{
using target::BuiltinLayoutKind;

constexpr std::array<LayoutRow, 15> kLayoutRows = {{{"bool", BuiltinLayoutKind::Bool},
                                                    {"byte", BuiltinLayoutKind::Byte},
                                                    {"char", BuiltinLayoutKind::Char},
                                                    {"short", BuiltinLayoutKind::Short},
                                                    {"ushort", BuiltinLayoutKind::UShort},
                                                    {"int", BuiltinLayoutKind::Int},
                                                    {"uint", BuiltinLayoutKind::UInt},
                                                    {"long", BuiltinLayoutKind::Long},
                                                    {"ulong", BuiltinLayoutKind::ULong},
                                                    {"nint", BuiltinLayoutKind::NInt},
                                                    {"nuint", BuiltinLayoutKind::NUInt},
                                                    {"float", BuiltinLayoutKind::Float},
                                                    {"double", BuiltinLayoutKind::Double},
                                                    {"enum", BuiltinLayoutKind::Enum},
                                                    {"pointer", BuiltinLayoutKind::Pointer}}};

std::string foldedPathKey(const std::filesystem::path& path)
{
    // EN: LKF-263: the case of the key is folded like the file system folds it (upperCasePathText) before
    //     the ASCII letters are lowered. The ASCII step no longer calls std::tolower, whose result for bytes
    //     above 0x7F depends on the global locale and could split a UTF-8 sequence. The path stays as the
    //     caller spelled it: a relative path is relative to its owner, not to the process directory.
    // ES: LKF-263: la caja de la clave se pliega como la pliega el sistema de archivos (upperCasePathText)
    //     antes de bajar las letras ASCII. El paso ASCII ya no llama a std::tolower, cuyo resultado para
    //     bytes mayores que 0x7F depende del locale global y podía partir una secuencia UTF-8. La ruta queda
    //     como la escribió el llamador: una relativa lo es a su dueño, no al directorio del proceso.
    const std::filesystem::path folded(upperCasePathText(path.lexically_normal().generic_wstring()));
    const std::u8string encoded = folded.generic_u8string();
    std::string key(reinterpret_cast<const char*>(encoded.data()), encoded.size());
    std::transform(key.begin(), key.end(), key.begin(),
                   [](unsigned char value)
                   {
                       return static_cast<char>(value >= 'A' && value <= 'Z' ? value + ('a' - 'A') : value);
                   });
    return key;
}

std::string foldedName(std::string value)
{
    std::transform(value.begin(), value.end(), value.begin(),
                   [](unsigned char character)
                   {
                       return static_cast<char>(std::tolower(character));
                   });
    return value;
}

std::string_view subsystemDisplayName(linker::WindowsExecutableSubsystem subsystem)
{
    return subsystem == linker::WindowsExecutableSubsystem::Windows ? "Windows GUI" : "Windows CUI";
}

std::string escapedStringLiteral(std::string_view value)
{
    std::string result;
    result.push_back('"');
    for (const char character : value)
    {
        switch (character)
        {
        case '\\':
            result += "\\\\";
            break;
        case '"':
            result += "\\\"";
            break;
        case '\n':
            result += "\\n";
            break;
        case '\r':
            result += "\\r";
            break;
        case '\t':
            result += "\\t";
            break;
        case '\0':
            result += "\\0";
            break;
        default:
        {
            // EN: LKF-260/582: a string literal rejects raw control bytes and invalid UTF-8, so every byte
            //     outside printable ASCII is spelled `\xHH`, which the lexer decodes back to that byte.
            // ES: LKF-260/582: un literal de cadena rechaza bytes de control crudos y UTF-8 inválido, así que
            //     todo byte fuera del ASCII imprimible se escribe `\xHH`, que el lexer decodifica a ese byte.
            const auto byte = static_cast<unsigned char>(character);
            if (byte < 0x20U || byte >= 0x7FU)
            {
                static constexpr char kHex[] = "0123456789ABCDEF";
                result += "\\x";
                result.push_back(kHex[byte >> 4U]);
                result.push_back(kHex[byte & 0xFU]);
            }
            else
            {
                result.push_back(character);
            }
            break;
        }
        }
    }
    result.push_back('"');
    return result;
}

std::vector<std::string> extractMetadataTypeModifiers(std::string& typeKey)
{
    std::vector<std::string> modifiers;
    while (!typeKey.empty())
    {
        if (typeKey.ends_with("[]"))
        {
            modifiers.emplace_back("[]");
            typeKey.resize(typeKey.size() - 2);
            continue;
        }
        if (typeKey.ends_with("*"))
        {
            modifiers.emplace_back("*");
            typeKey.pop_back();
            continue;
        }
        if (typeKey.ends_with("]"))
        {
            const std::size_t open = typeKey.find_last_of('[');
            if (open == std::string::npos)
            {
                break;
            }
            modifiers.push_back(typeKey.substr(open));
            typeKey.resize(open);
            continue;
        }
        break;
    }
    return modifiers;
}

bool sourceIteratorTypeForMetadataKey(std::string_view typeKey, std::string_view prefix, std::string_view sourceName,
                                      std::string& sourceType, std::string& error)
{
    const std::string rest = std::string(typeKey.substr(prefix.size()));
    const std::size_t pipe = rest.find('|');
    const std::string itemKey = pipe == std::string::npos ? rest : rest.substr(0, pipe);
    const std::string errorKey = pipe == std::string::npos ? std::string{} : rest.substr(pipe + 1);
    std::string itemSource;
    std::string errorSource;
    if (!sourceTypeForMetadataKey(itemKey, itemSource, error))
    {
        return false;
    }
    if (!errorKey.empty() && !sourceTypeForMetadataKey(errorKey, errorSource, error))
    {
        return false;
    }
    sourceType = std::string(sourceName) + "<" + itemSource;
    if (!errorKey.empty())
    {
        sourceType += ", " + errorSource;
    }
    sourceType += ">";
    return true;
}

bool sourceFutureTypeForMetadataKey(std::string_view typeKey, std::string& sourceType, std::string& error,
                                    const interop::LibraryMetadata* metadata = nullptr)
{
    const auto inner = language::futureInnerTypeKey(typeKey);
    if (!inner.has_value())
    {
        error = "metadata contains malformed future type key '" + std::string(typeKey) + "'";
        return false;
    }
    const auto errorKey = language::futureErrorTypeKey(typeKey);
    std::string itemSource;
    std::string errorSource;
    // Nested generic names need the producer's specialization table even when
    // the consumer never instantiates the corresponding template itself.
    const auto render = [&](std::string_view key, std::string& result)
    {
        if (metadata != nullptr)
        {
            return sourceTypeForMetadataKey(*metadata, std::string(key), result, error);
        }
        return sourceTypeForMetadataKey(std::string(key), result, error);
    };
    if (!render(*inner, itemSource))
    {
        return false;
    }
    if (errorKey.has_value() && !render(*errorKey, errorSource))
    {
        return false;
    }
    sourceType = "Future<" + itemSource;
    if (errorKey.has_value())
    {
        sourceType += ", " + errorSource;
    }
    sourceType += ">";
    return true;
}

// EN: T08-002: spells a `const` pointee in a callback parameter or result as NativeSharp writes it,
//     `T const*`, so the materialized signature keeps the readonly identity flag. Returns false when
//     the spelling has no pointer to qualify.
// ES: T08-002: escribe un dato apuntado `const` de un parámetro o resultado de callback como lo escribe
//     NativeSharp, `T const*`, para que la firma materializada conserve la marca readonly de la identidad.
//     Devuelve false cuando la escritura no tiene un puntero que calificar.
bool spellReadonlyPointee(std::string& sourceType)
{
    const std::size_t star = sourceType.find('*');
    if (star == std::string::npos || star == 0)
    {
        return false;
    }
    sourceType.insert(star, " const");
    return true;
}

// EN: T08-D03: spells a `volatile` pointee as `T volatile*` (after `const` when both apply). Only materialized
//     public-API sources accept this spelling; the identity keeps the `:volatile-pointee:` flag.
// ES: T08-D03: escribe un dato apuntado `volatile` como `T volatile*` (despues de `const` si van los dos). Solo
//     las fuentes de API publica materializadas aceptan esta escritura; la identidad conserva la marca.
bool spellVolatilePointee(std::string& sourceType)
{
    const std::size_t star = sourceType.find('*');
    if (star == std::string::npos || star == 0)
    {
        return false;
    }
    sourceType.insert(star, " volatile");
    return true;
}

bool sourceCoreTypeForMetadataKey(const std::string& typeKey, std::string& sourceType, std::string& error)
{
    if (typeKey.starts_with("fn:"))
    {
        const auto function = language::parseFunctionTypeIdentity(typeKey);
        if (!function || function->carrier != language::FunctionCarrier::Pointer ||
            function->callingConvention == language::CallingConvention::NativeSharp ||
            (function->variadic &&
             (function->parameters.empty() || (function->callingConvention != language::CallingConvention::C &&
                                               function->callingConvention != language::CallingConvention::Win64))) ||
            function->isUnsafe || function->isNoHeap || function->isAsync || function->nullable ||
            !function->lifetime.empty() || !function->errorType.empty())
        {
            error = "metadata-backed source import cannot materialize this function type";
            return false;
        }
        sourceType = "fn* ";
        sourceType += function->callingConvention == language::CallingConvention::C
                          ? "C"
                          : std::string(language::callingConventionName(function->callingConvention));
        sourceType += "(";
        for (std::size_t i = 0; i < function->parameters.size(); ++i)
        {
            std::string parameter;
            if (!sourceTypeForMetadataKey(function->parameters[i], parameter, error))
            {
                return false;
            }
            if ((language::functionParameterPointeeReadonly(*function, i) && !spellReadonlyPointee(parameter)) ||
                (language::functionParameterPointeeVolatile(*function, i) && !spellVolatilePointee(parameter)) ||
                // T19-038: `_Atomic T*` has no NativeSharp spelling. / `_Atomic T*` no tiene grafia NativeSharp.
                language::functionParameterPointeeAtomic(*function, i))
            {
                error = "metadata-backed source import cannot materialize this function type";
                return false;
            }
            if (i != 0)
            {
                sourceType += ", ";
            }
            sourceType += parameter;
        }
        if (function->variadic)
        {
            sourceType += ", ...";
        }
        std::string result;
        if (!sourceTypeForMetadataKey(function->result, result, error))
        {
            return false;
        }
        if ((function->resultPointeeReadonly && !spellReadonlyPointee(result)) ||
            (function->resultPointeeVolatile && !spellVolatilePointee(result)) || function->resultPointeeAtomic)
        {
            error = "metadata-backed source import cannot materialize this function type";
            return false;
        }
        sourceType += ") -> " + result;
        return true;
    }
    if (typeKey.starts_with("builtin:"))
    {
        sourceType = typeKey.substr(8);
    }
    else if (typeKey.starts_with("type:"))
    {
        const std::string identity = typeKey.substr(5);
        const std::size_t moduleSeparator = identity.find("::");
        if (moduleSeparator == std::string::npos)
        {
            error = "metadata contains malformed named type key '" + typeKey + "'";
            return false;
        }
        sourceType = identity.substr(moduleSeparator + 2);
        std::replace(sourceType.begin(), sourceType.end(), '+', '.');
        if (sourceType.find('`') != std::string::npos)
        {
            error = "metadata-backed source import does not yet support open generic "
                    "type key '" +
                    typeKey + "'";
            return false;
        }
    }
    else if (typeKey.starts_with("async-iterator:"))
    {
        // NS304-T07-F08: the opaque async-stream surface materializes as AsyncIterator<item, error>.
        return sourceIteratorTypeForMetadataKey(typeKey, "async-iterator:", "AsyncIterator", sourceType, error);
    }
    else if (typeKey.starts_with("iterator:"))
    {
        // NS304-T06-F08: the opaque iterator surface materializes as Iterator<item> (or <item, error>).
        return sourceIteratorTypeForMetadataKey(typeKey, "iterator:", "Iterator", sourceType, error);
    }
    else if (typeKey.starts_with("future:"))
    {
        return sourceFutureTypeForMetadataKey(typeKey, sourceType, error);
    }
    else if (typeKey.starts_with("mask<") || typeKey.starts_with("simd<"))
    {
        const auto simd = language::parsePortableSimdType(typeKey);
        // Guard the product without multiplication: malformed metadata must not
        // exploit unsigned overflow in the portable width validation.
        if (!simd || simd->laneCount > 512U / simd->laneBits || language::portableSimdTypeIdentity(*simd) != typeKey)
        {
            error = "metadata-backed source import cannot materialize type key '" + typeKey + "'";
            return false;
        }
        // The portable SIMD parser accepts only builtin lane keys.
        const std::string laneSource = simd->laneTypeKey.substr(8);
        sourceType =
            std::string(simd->mask ? "mask<" : "simd<") + laneSource + ", " + std::to_string(simd->laneCount) + ">";
    }
    else
    {
        error = "metadata-backed source import cannot materialize type key '" + typeKey + "'";
        return false;
    }
    return true;
}

bool sourceTypeForMetadataKey(std::string typeKey, std::string& sourceType, std::string& error)
{
    const std::vector<std::string> modifiers = extractMetadataTypeModifiers(typeKey);
    if (!sourceCoreTypeForMetadataKey(typeKey, sourceType, error))
    {
        return false;
    }
    for (auto iterator = modifiers.rbegin(); iterator != modifiers.rend(); ++iterator)
    {
        sourceType += *iterator;
    }
    return true;
}

std::string ownershipPrefix(interop::LibraryMetadataOwnershipKind ownership)
{
    switch (ownership)
    {
    case interop::LibraryMetadataOwnershipKind::Owned:
        return "owned ";
    case interop::LibraryMetadataOwnershipKind::Borrowed:
        return "borrowed ";
    case interop::LibraryMetadataOwnershipKind::None:
        return {};
    }
    return {};
}

std::string lifetimeAnnotation(std::string_view lifetime)
{
    if (lifetime.empty() || lifetime.starts_with("$p"))
    {
        return {};
    }
    return "[" + std::string(lifetime) + "]";
}

std::string ownershipPrefix(interop::LibraryMetadataOwnershipKind ownership, std::string_view lifetime)
{
    if (ownership != interop::LibraryMetadataOwnershipKind::Borrowed || lifetimeAnnotation(lifetime).empty())
    {
        return ownershipPrefix(ownership);
    }
    return "borrowed" + lifetimeAnnotation(lifetime) + " ";
}

// DLL-P4 publication rule. A member that legal consumer source can name directly must have an
// importable entry. Public members qualify everywhere; protected members qualify through a
// consumer-owned derived class (including `base.Foo()`). Internal/private implementation details
// remain in producer-owned dispatch tables and must not be over-exported.
bool hasConsumerCallableAccessibility(const std::uint8_t accessibility) noexcept
{
    constexpr std::uint8_t kPrivateAccessibility = 0U;
    constexpr std::uint8_t kProtectedAccessibility = 1U;
    constexpr std::uint8_t kInternalAccessibility = 2U;
    constexpr std::uint8_t kPublicAccessibility = 3U;
    // EN: T08-D19: NSMETA carries a private or internal member only when a published template of its type names it;
    //     it is materialized with its own accessibility, so only the template (inside the type) can use it.
    // ES: T08-D19: NSMETA solo lleva un miembro privado o interno cuando una plantilla publicada de su tipo lo nombra;
    //     se materializa con su accesibilidad, asi que solo la plantilla (dentro del tipo) puede usarlo.
    return accessibility == kProtectedAccessibility || accessibility == kPublicAccessibility ||
           accessibility == kPrivateAccessibility || accessibility == kInternalAccessibility;
}

bool hasConsumerCallableAccessibility(const frontend::ClassMemberAccessibility accessibility) noexcept
{
    return accessibility == frontend::ClassMemberAccessibility::Protected ||
           accessibility == frontend::ClassMemberAccessibility::Public;
}

bool isConsumerCallableNativeMethod(const interop::LibraryMetadataMember& member) noexcept
{
    constexpr std::uint32_t kAbstract = 1U << 5U;
    constexpr std::uint32_t kExternC = 1U << 8U;
    constexpr std::uint32_t kExportedC = 1U << 9U;
    constexpr std::uint32_t kCompilerGenerated = 1U << 10U;
    constexpr std::uint32_t kExcluded = kAbstract | kCompilerGenerated;
    constexpr std::uint8_t kMethodKind = 2U;
    return member.kind == kMethodKind && hasConsumerCallableAccessibility(member.accessibility) &&
           (member.flags & kExcluded) == 0U && ((member.flags & kExternC) == 0U || (member.flags & kExportedC) != 0U) &&
           !member.mangledName.empty();
}

std::string metadataBaseTypeKey(std::string typeKey)
{
    while (!typeKey.empty())
    {
        if (typeKey.ends_with("[]"))
        {
            typeKey.resize(typeKey.size() - 2);
            continue;
        }
        if (typeKey.ends_with('*'))
        {
            typeKey.pop_back();
            continue;
        }
        if (typeKey.ends_with(']'))
        {
            const std::size_t open = typeKey.find_last_of('[');
            if (open != std::string::npos)
            {
                typeKey.resize(open);
                continue;
            }
        }
        break;
    }
    return typeKey;
}

// The metadata spelling of an open generic declaration carries CLR-style arity
// (`Module::Namespace.Type`1`).  That spelling is intentionally rejected by
// sourceTypeForMetadataKey(): it is not a complete source type until arguments
// have been supplied.  The parser's declaration lookahead needs less
// information, however; it only needs to know that `Type` can begin a type.
// Keep that lexical concern separate from metadata type materialization so a
// reconstructed template can name a generic base that is emitted later in the
// same source buffer.
void appendParserKnownTypeNames(const interop::LibraryMetadata& metadata, const std::string& writtenTypeKey,
                                std::vector<std::string>& knownTypeNames)
{
    const std::string typeKey = metadataBaseTypeKey(writtenTypeKey);
    if (!typeKey.starts_with("type:"))
    {
        return;
    }

    const std::string_view identity(typeKey.data() + 5U, typeKey.size() - 5U);
    const std::size_t moduleSeparator = identity.find("::");
    if (moduleSeparator == std::string_view::npos || moduleSeparator + 2U == identity.size())
    {
        return;
    }

    std::string sourceName;
    sourceName.reserve(identity.size() - moduleSeparator - 2U);
    bool skippingArity = false;
    for (const char character : identity.substr(moduleSeparator + 2U))
    {
        if (character == '`')
        {
            skippingArity = true;
            continue;
        }
        if (skippingArity && character >= '0' && character <= '9')
        {
            continue;
        }
        skippingArity = false;
        sourceName.push_back(character == '+' ? '.' : character);
    }
    if (sourceName.empty())
    {
        return;
    }

    knownTypeNames.push_back(sourceName);
    const std::size_t terminalSeparator = sourceName.find_last_of('.');
    knownTypeNames.push_back(terminalSeparator == std::string::npos ? sourceName
                                                                    : sourceName.substr(terminalSeparator + 1U));

    const std::string_view module = identity.substr(0, moduleSeparator);
    if (!module.empty() && module != metadata.moduleName)
    {
        knownTypeNames.push_back(std::string(module) + "::" + sourceName);
    }
}

const interop::LibraryMetadataType* metadataTypeForKey(const interop::LibraryMetadata& metadata,
                                                       const std::string& typeKey)
{
    const std::string base = metadataBaseTypeKey(typeKey);
    if (!base.starts_with("type:"))
    {
        return nullptr;
    }
    const std::string_view identity(base.data() + 5, base.size() - 5);
    const auto found = std::lower_bound(metadata.types.begin(), metadata.types.end(), identity,
                                        [](const interop::LibraryMetadataType& candidate, std::string_view value)
                                        {
                                            return candidate.identityKey < value;
                                        });
    return found == metadata.types.end() || found->identityKey != identity ? nullptr : &*found;
}

std::optional<std::string>
metadataSpecializedTypeKey(const interop::LibraryMetadataGenericSpecialization& specialization)
{
    constexpr std::uint8_t kGenericMethodKind = 3U;
    if (specialization.kind == kGenericMethodKind || specialization.templateKey.empty() ||
        specialization.specializedName.empty())
    {
        return std::nullopt;
    }
    const std::size_t moduleSeparator = specialization.templateKey.find("::");
    if (moduleSeparator == std::string::npos)
    {
        return std::nullopt;
    }
    const std::size_t terminal = specialization.templateKey.find_last_of(".+");
    const std::size_t terminalBegin =
        terminal == std::string::npos || terminal < moduleSeparator + 2U ? moduleSeparator + 2U : terminal + 1U;
    if (specialization.templateKey.find('`', terminalBegin) == std::string::npos)
    {
        return std::nullopt;
    }
    return "type:" + specialization.templateKey.substr(0, terminalBegin) + specialization.specializedName;
}

std::optional<std::string> metadataTypeModule(const std::string& writtenTypeKey)
{
    const std::string typeKey = metadataBaseTypeKey(writtenTypeKey);
    if (!typeKey.starts_with("type:"))
    {
        return std::nullopt;
    }
    const std::size_t separator = typeKey.find("::", 5U);
    if (separator == std::string::npos || separator == 5U)
    {
        return std::nullopt;
    }
    return typeKey.substr(5U, separator - 5U);
}

bool metadataProvidesType(const interop::LibraryMetadata& metadata, const std::string& writtenTypeKey)
{
    const std::string typeKey = metadataBaseTypeKey(writtenTypeKey);
    if (metadataTypeForKey(metadata, typeKey) != nullptr)
    {
        return true;
    }
    if (std::ranges::any_of(metadata.genericSpecializations,
                            [&](const auto& specialization)
                            {
                                const std::optional<std::string> candidate = metadataSpecializedTypeKey(specialization);
                                return candidate.has_value() && *candidate == typeKey;
                            }))
    {
        return true;
    }
    const auto owner = metadataTypeModule(typeKey);
    if (!owner || *owner != metadata.moduleName || metadata.cppCRecordCatalog.empty())
    {
        return false;
    }
    std::string error;
    if (!interop::metadata_detail::verifyBinaryClosureMetadata(metadata, error))
    {
        return false;
    }
    std::vector<interop::CppCRecordSnapshot> records;
    std::vector<interop::CppCEnumSnapshot> enums;
    if (!interop::metadata_detail::decodeCTypeCatalogByContent(metadata.cppCRecordCatalog, records, enums, error))
    {
        return false;
    }
    return std::ranges::any_of(records,
                               [&](const auto& record)
                               {
                                   return "type:" + record.identityKey == typeKey;
                               }) ||
           std::ranges::any_of(enums,
                               [&](const auto& enumeration)
                               {
                                   return "type:" + enumeration.identityKey == typeKey;
                               });
}

bool validatePrecompiledExternalTypeClosure(
    std::span<const LoadedPrecompiledMetadata> loaded,
    const std::unordered_map<std::string, std::filesystem::path>& sourceProjects, std::string& error)
{
    std::unordered_map<std::string, const interop::LibraryMetadata*> modules;
    for (const LoadedPrecompiledMetadata& entry : loaded)
    {
        modules.emplace(entry.metadata->moduleName, entry.metadata.get());
    }

    std::set<std::string> failures;
    for (const LoadedPrecompiledMetadata& entry : loaded)
    {
        for (const std::string& typeKey : entry.metadata->externalTypeKeys)
        {
            const std::optional<std::string> owner = metadataTypeModule(typeKey);
            if (!owner.has_value())
            {
                failures.insert("module '" + entry.metadata->moduleName + "' records malformed external type '" +
                                typeKey + "'");
                continue;
            }
            const auto provider = modules.find(*owner);
            if (provider == modules.end())
            {
                // A project source node in the same graph is the authoritative provider. Its
                // declaration is validated by ordinary name binding after metadata is parsed.
                if (sourceProjects.contains(*owner))
                {
                    continue;
                }
                failures.insert("module '" + entry.metadata->moduleName + "' requires external type '" + typeKey +
                                "', but LibraryReference module '" + *owner + "' is not present");
                continue;
            }
            if (!metadataProvidesType(*provider->second, typeKey))
            {
                failures.insert("module '" + entry.metadata->moduleName + "' requires external type '" + typeKey +
                                "', but provider module '" + *owner + "' does not declare it");
            }
        }
    }
    if (failures.empty())
    {
        return true;
    }
    error = "precompiled LibraryReference type closure is incomplete";
    for (const std::string& failure : failures)
    {
        error += "\n  " + failure;
    }
    return false;
}

bool sourceTypeForGenericSpecialization(const interop::LibraryMetadata& metadata,
                                        const interop::LibraryMetadataGenericSpecialization& specialization,
                                        std::string& sourceType, std::string& error);

bool sourceTypeForMetadataKey(const interop::LibraryMetadata& metadata, const std::string& typeKey,
                              std::string& sourceType, std::string& error)
{
    const std::string baseTypeKey = metadataBaseTypeKey(typeKey);
    if (baseTypeKey.starts_with("future:"))
    {
        if (!sourceFutureTypeForMetadataKey(baseTypeKey, sourceType, error, &metadata))
        {
            return false;
        }
        sourceType += typeKey.substr(baseTypeKey.size());
        return true;
    }
    const bool tupleReference = typeKey.size() == baseTypeKey.size() + 1U && typeKey.ends_with('*');
    if (frontend::ProjectTypeConversion::isTuple(typeKey) ||
        (tupleReference && frontend::ProjectTypeConversion::isTuple(baseTypeKey)))
    {
        struct Item
        {
            std::string value;
            bool literal;
        };

        std::vector<Item> pending{{tupleReference ? baseTypeKey : typeKey, false}};
        std::string converted;
        while (!pending.empty())
        {
            Item item = std::move(pending.back());
            pending.pop_back();
            if (item.literal)
            {
                converted += item.value;
                continue;
            }
            if (frontend::ProjectTypeConversion::isTuple(item.value))
            {
                const auto elements = frontend::ProjectTypeConversion::tupleElementTypeKeys(item.value);
                if (!elements.has_value())
                {
                    error = "metadata contains malformed tuple type key '" + item.value + "'";
                    return false;
                }
                converted += '(';
                pending.push_back({elements->size() == 1U ? ",)" : ")", true});
                for (std::size_t i = elements->size(); i > 0; --i)
                {
                    pending.push_back({(*elements)[i - 1U], false});
                    if (i > 1U)
                    {
                        pending.push_back({", ", true});
                    }
                }
                continue;
            }
            if (frontend::ProjectTypeConversion::isNumeric(item.value) || item.value == "builtin:bool")
            {
                converted += item.value.substr(8U);
                continue;
            }
            if (item.value.starts_with("simd<") || item.value.starts_with("mask<"))
            {
                std::string elementSource;
                if (!sourceTypeForMetadataKey(item.value, elementSource, error))
                {
                    return false;
                }
                converted += elementSource;
                continue;
            }
            const auto specialization = std::ranges::find_if(
                metadata.genericSpecializations,
                [&](const auto& candidate)
                {
                    const auto key = metadataSpecializedTypeKey(candidate);
                    return (candidate.templateKey == "NativeSharpCore::NativeSharp.Core.SharedView`1" ||
                            candidate.templateKey == "NativeSharpCore::NativeSharp.Core.Arc`1" ||
                            candidate.templateKey == "NativeSharpCore::NativeSharp.Core.WeakArc`1" ||
                            candidate.templateKey == "NativeSharpCore::NativeSharp.Core.Rc`1" ||
                            candidate.templateKey == "NativeSharpCore::NativeSharp.Core.WeakRc`1") &&
                           key.has_value() && *key == item.value;
                });
            if (specialization != metadata.genericSpecializations.end())
            {
                std::string elementSource;
                if (!sourceTypeForGenericSpecialization(metadata, *specialization, elementSource, error))
                {
                    return false;
                }
                converted += elementSource;
                continue;
            }
            error = "metadata-backed tuple source import cannot yet materialize element '" + item.value + "'";
            return false;
        }
        sourceType = std::move(converted);
        if (tupleReference)
        {
            sourceType += '*';
        }
        return true;
    }
    if (metadataTypeForKey(metadata, baseTypeKey) == nullptr)
    {
        const auto specialization =
            std::ranges::find_if(metadata.genericSpecializations,
                                 [&](const auto& candidate)
                                 {
                                     const std::optional<std::string> candidateTypeKey =
                                         metadataSpecializedTypeKey(candidate);
                                     return candidateTypeKey.has_value() && *candidateTypeKey == baseTypeKey;
                                 });
        if (specialization != metadata.genericSpecializations.end())
        {
            if (!sourceTypeForGenericSpecialization(metadata, *specialization, sourceType, error))
            {
                return false;
            }
            sourceType += typeKey.substr(baseTypeKey.size());
            return true;
        }
    }
    if (!sourceTypeForMetadataKey(typeKey, sourceType, error))
    {
        return false;
    }

    // A canonical NSMETA key owns more identity than its C#-style namespace spelling:
    // `type:Module::Namespace.Type`. The public-source bridge used to discard `Module::`, which
    // is harmless only while exactly one visible module declares that name. Store templates are
    // commonly visible both from their source ProjectReference and from a LibraryReference's
    // materialized template closure, so the unqualified spelling can bind to two templates. Keep
    // the module for every external named type; declarations owned by this metadata module remain
    // ordinary source names so their reconstructed bodies can refer to one another naturally.
    if (baseTypeKey.starts_with("type:"))
    {
        const std::string_view identity(baseTypeKey.data() + 5U, baseTypeKey.size() - 5U);
        const std::size_t moduleSeparator = identity.find("::");
        if (moduleSeparator != std::string_view::npos && identity.substr(0, moduleSeparator) != metadata.moduleName)
        {
            sourceType.insert(0, std::string(identity.substr(0, moduleSeparator)) + "::");
        }
    }
    return true;
}

bool sourceTypeForGenericSpecialization(const interop::LibraryMetadata& metadata,
                                        const interop::LibraryMetadataGenericSpecialization& specialization,
                                        std::string& sourceType, std::string& error)
{
    constexpr std::uint8_t kGenericMethodKind = 3U;
    if (specialization.kind == kGenericMethodKind)
    {
        error = "metadata method specialization cannot be used as a type";
        return false;
    }
    const std::size_t moduleSeparator = specialization.templateKey.find("::");
    if (moduleSeparator == std::string::npos)
    {
        error = "metadata contains malformed generic template key '" + specialization.templateKey + "'";
        return false;
    }
    const std::size_t terminal = specialization.templateKey.find_last_of(".+");
    const std::size_t terminalBegin =
        terminal == std::string::npos || terminal < moduleSeparator + 2U ? moduleSeparator + 2U : terminal + 1U;
    const std::size_t arity = specialization.templateKey.find('`', terminalBegin);
    if (arity == std::string::npos || specialization.typeArguments.empty())
    {
        error =
            "metadata contains an incomplete closed generic specialization '" + specialization.specializationKey + "'";
        return false;
    }

    const std::string_view templateModule(specialization.templateKey.data(), moduleSeparator);
    sourceType = specialization.templateKey.substr(moduleSeparator + 2U, arity - (moduleSeparator + 2U));
    std::replace(sourceType.begin(), sourceType.end(), '+', '.');
    if (templateModule != metadata.moduleName)
    {
        sourceType.insert(0, std::string(templateModule) + "::");
    }
    sourceType.push_back('<');
    for (std::size_t index = 0; index < specialization.typeArguments.size(); ++index)
    {
        if (index != 0U)
        {
            sourceType += ", ";
        }
        const std::string& argument = specialization.typeArguments[index];
        std::string argumentType;
        if (argument.starts_with("generic:"))
        {
            const std::string_view requested(argument.data() + 8U, argument.size() - 8U);
            const auto nested = std::ranges::find_if(metadata.genericSpecializations,
                                                     [&](const auto& candidate)
                                                     {
                                                         return requested == candidate.specializationKey;
                                                     });
            if (nested == metadata.genericSpecializations.end() ||
                !sourceTypeForGenericSpecialization(metadata, *nested, argumentType, error))
            {
                if (nested == metadata.genericSpecializations.end())
                {
                    error = "metadata generic specialization '" + specialization.specializationKey +
                            "' refers to missing nested specialization '" + std::string(requested) + "'";
                }
                return false;
            }
        }
        else if (argument.starts_with("type:") || argument.starts_with("builtin:"))
        {
            if (!sourceTypeForMetadataKey(metadata, argument, argumentType, error))
            {
                return false;
            }
        }
        else
        {
            // NSMETA stored readable spellings.  Builtins remain valid as written; the
            // producer-side fix now stores canonical named identities for cross-module demands.
            argumentType = argument;
        }
        sourceType += argumentType;
    }
    sourceType.push_back('>');
    return true;
}

void Driver::printDataLayout(std::ostream& output)
{
    const target::TargetDataLayout dataLayout = target::TargetDataLayout::WindowsX64();
    output << "endianness: little\n"
           << "max-natural-alignment: " << dataLayout.maximumNaturalAlignment() << "\n"
           << "type size align\n";

    for (const LayoutRow& row : kLayoutRows)
    {
        const target::TypeLayout layout = dataLayout.layoutOf(row.kind);
        output << row.name << ' ' << layout.size << ' ' << layout.alignment << '\n';
    }
}
} // namespace nativesharp::driver
