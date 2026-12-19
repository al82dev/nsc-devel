#include "../Internal/DriverInternal.h"

namespace nativesharp::driver
{
using target::BuiltinLayoutKind;

namespace public_surface_support
{
std::string escapedStringLiteral(std::string_view value)
{
    return ::nativesharp::driver::escapedStringLiteral(value);
}

bool sourceTypeForMetadataKey(std::string typeKey, std::string& sourceType, std::string& error)
{
    return ::nativesharp::driver::sourceTypeForMetadataKey(std::move(typeKey), sourceType, error);
}

bool sourceTypeForMetadataKey(const interop::LibraryMetadata& metadata, const std::string& typeKey,
                              std::string& sourceType, std::string& error)
{
    return ::nativesharp::driver::sourceTypeForMetadataKey(metadata, typeKey, sourceType, error);
}

std::string ownershipPrefix(interop::LibraryMetadataOwnershipKind ownership)
{
    return ::nativesharp::driver::ownershipPrefix(ownership);
}

std::string ownershipPrefix(interop::LibraryMetadataOwnershipKind ownership, std::string_view lifetime)
{
    return ::nativesharp::driver::ownershipPrefix(ownership, lifetime);
}

std::string lifetimeAnnotation(std::string_view lifetime)
{
    return ::nativesharp::driver::lifetimeAnnotation(lifetime);
}

std::string metadataBaseTypeKey(std::string typeKey)
{
    return ::nativesharp::driver::metadataBaseTypeKey(std::move(typeKey));
}

void appendParserKnownTypeNames(const interop::LibraryMetadata& metadata, const std::string& writtenTypeKey,
                                std::vector<std::string>& knownTypeNames)
{
    ::nativesharp::driver::appendParserKnownTypeNames(metadata, writtenTypeKey, knownTypeNames);
}

const interop::LibraryMetadataType* metadataTypeForKey(const interop::LibraryMetadata& metadata,
                                                       const std::string& typeKey)
{
    return ::nativesharp::driver::metadataTypeForKey(metadata, typeKey);
}

bool isPubliclyReachableMetadataType(const interop::LibraryMetadata& metadata,
                                     const interop::LibraryMetadataType& type) noexcept
{
    return ::nativesharp::driver::isPubliclyReachableMetadataType(metadata, type);
}

bool canMaterializePrecompiledDeclaration(const interop::LibraryMetadata& metadata,
                                          const interop::LibraryMetadataMember& member)
{
    return ::nativesharp::driver::canMaterializePrecompiledDeclaration(metadata, member);
}

namespace
{
constexpr std::string_view kTypeKeyPrefix = "type:";

bool isTypeKeyNameByte(char value) noexcept
{
    const unsigned char byte = static_cast<unsigned char>(value);
    return (byte >= 'a' && byte <= 'z') || (byte >= 'A' && byte <= 'Z') || (byte >= '0' && byte <= '9') ||
           byte == '_' || byte >= 0x80U;
}

bool isTypeKeyModuleByte(char value) noexcept
{
    return isTypeKeyNameByte(value) || value == '-' || value == '.';
}

bool isTypeKeyQualifiedNameByte(char value) noexcept
{
    return isTypeKeyNameByte(value) || value == '.' || value == '+' || value == '`' || value == '$';
}

void enqueueContractTypeKeys(std::string_view text, std::vector<std::string>& pending)
{
    if (text.empty())
    {
        return;
    }
    bool foundEmbedded = false;
    std::size_t cursor = 0;
    while ((cursor = text.find(kTypeKeyPrefix, cursor)) != std::string_view::npos)
    {
        const std::size_t keyStart = cursor;
        cursor += kTypeKeyPrefix.size();
        const std::size_t moduleBegin = cursor;
        while (cursor < text.size() && isTypeKeyModuleByte(text[cursor]))
        {
            ++cursor;
        }
        if (cursor == moduleBegin || cursor + 1U >= text.size() || text[cursor] != ':' || text[cursor + 1U] != ':')
        {
            continue;
        }
        cursor += 2U;
        const std::size_t nameBegin = cursor;
        while (cursor < text.size() && isTypeKeyQualifiedNameByte(text[cursor]))
        {
            ++cursor;
        }
        if (cursor == nameBegin)
        {
            continue;
        }
        pending.emplace_back(text.substr(keyStart, cursor - keyStart));
        foundEmbedded = true;
    }
    if (!foundEmbedded && text.starts_with(kTypeKeyPrefix))
    {
        pending.emplace_back(text);
    }
}
} // namespace

void collectMaterializedContractTypes(const interop::LibraryMetadata& metadata, const std::string& typeKey,
                                      std::set<std::string>& identities)
{
    std::vector<std::string> pending;
    enqueueContractTypeKeys(typeKey, pending);
    while (!pending.empty())
    {
        std::string currentKey = std::move(pending.back());
        pending.pop_back();
        const interop::LibraryMetadataType* type = ::nativesharp::driver::metadataTypeForKey(metadata, currentKey);
        if (type == nullptr || !identities.insert(type->identityKey).second)
        {
            continue;
        }
        const std::size_t moduleSeparator = type->identityKey.find("::");
        const std::size_t plusPos = type->identityKey.find_last_of('+');
        if (moduleSeparator != std::string::npos && plusPos != std::string::npos && plusPos > moduleSeparator + 1U)
        {
            pending.push_back("type:" + type->identityKey.substr(0, plusPos));
        }
        for (auto field = type->fields.rbegin(); field != type->fields.rend(); ++field)
        {
            enqueueContractTypeKeys(field->typeKey, pending);
        }
        for (auto item = type->associatedItems.rbegin(); item != type->associatedItems.rend(); ++item)
        {
            enqueueContractTypeKeys(item->typeKey, pending);
        }
        for (auto variantCase = type->variantCases.rbegin(); variantCase != type->variantCases.rend(); ++variantCase)
        {
            enqueueContractTypeKeys(variantCase->payloadTypeKey, pending);
        }
        for (auto interfaceType = type->interfaceTypeKeys.rbegin(); interfaceType != type->interfaceTypeKeys.rend();
             ++interfaceType)
        {
            enqueueContractTypeKeys(*interfaceType, pending);
        }
        enqueueContractTypeKeys(type->baseTypeKey, pending);
        enqueueContractTypeKeys(type->enumUnderlyingTypeKey, pending);
        for (auto parameter = type->delegateParameterTypeKeys.rbegin();
             parameter != type->delegateParameterTypeKeys.rend(); ++parameter)
        {
            enqueueContractTypeKeys(*parameter, pending);
        }
        enqueueContractTypeKeys(type->delegateErrorTypeKey, pending);
        enqueueContractTypeKeys(type->delegateReturnTypeKey, pending);
    }
}

std::string_view sourceAccessibility(std::uint8_t accessibility) noexcept
{
    return ::nativesharp::driver::sourceAccessibility(accessibility);
}

const interop::LibraryMetadataMember* metadataFieldMember(const interop::LibraryMetadata& metadata,
                                                          const interop::LibraryMetadataType& type,
                                                          std::string_view name)
{
    return ::nativesharp::driver::metadataFieldMember(metadata, type, name);
}

const interop::LibraryMetadataMember* metadataEventForBacking(const interop::LibraryMetadata& metadata,
                                                              const interop::LibraryMetadataType& type,
                                                              const interop::LibraryMetadataField& field)
{
    return ::nativesharp::driver::metadataEventForBacking(metadata, type, field);
}

std::string enumConstantSource(const interop::LibraryMetadataType& type, std::uint64_t bits)
{
    return ::nativesharp::driver::enumConstantSource(type, bits);
}

bool metadataConstantSource(const interop::LibraryMetadataMember& member, std::string& source, std::string& error)
{
    return ::nativesharp::driver::metadataConstantSource(member, source, error);
}

std::string_view metadataOperatorToken(std::string_view name) noexcept
{
    return ::nativesharp::driver::metadataOperatorToken(name);
}

std::string parameterPassPrefix(interop::LibraryMetadataParameterPassKind passKind, std::string_view lifetime)
{
    return ::nativesharp::driver::parameterPassPrefix(passKind, lifetime);
}

bool sourceDefaultValue(const interop::LibraryMetadataParameter& parameter, std::string& source, std::string& error)
{
    return ::nativesharp::driver::sourceDefaultValue(parameter, source, error);
}
} // namespace public_surface_support
} // namespace nativesharp::driver
