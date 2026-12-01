#include "CppCallbackTypeOrigins.h"

#include "nativesharp/Language/CallableSemantics.h"

namespace nativesharp::frontend
{
namespace
{
// Adds the C function pointer types of `typeKey`: the type itself and those of its parameters and result.
void addCallbackTypes(std::string_view typeKey, std::set<std::string, std::less<>>& keys, std::size_t depth)
{
    if (depth > 8)
    {
        return;
    }
    std::optional<language::FunctionType> type = language::parseFunctionTypeIdentity(typeKey);
    if (!type.has_value())
    {
        return;
    }
    if (type->carrier != language::FunctionCarrier::Pointer)
    {
        return;
    }
    for (const std::string& parameter : type->parameters)
    {
        addCallbackTypes(parameter, keys, depth + 1);
    }
    addCallbackTypes(type->result, keys, depth + 1);
    type->nullable = false;
    keys.insert(language::functionTypeIdentity(*type));
}

void addMemberTypes(const ClassMemberSymbol& member, std::set<std::string, std::less<>>& keys)
{
    addCallbackTypes(member.declaredTypeKey, keys, 0);
    for (const MethodParameterSymbol& parameter : member.parameters)
    {
        addCallbackTypes(parameter.typeKey, keys, 0);
        addCallbackTypes(parameter.pointeeTypeKey, keys, 0);
    }
}
}

std::string cppCallbackTypeKey(std::string_view typeKey)
{
    std::optional<language::FunctionType> type = language::parseFunctionTypeIdentity(typeKey);
    if (!type.has_value())
    {
        return {};
    }
    if (type->carrier != language::FunctionCarrier::Pointer)
    {
        return {};
    }
    type->nullable = false;
    return language::functionTypeIdentity(*type);
}

std::set<std::string, std::less<>> collectCppCallbackTypeKeys(
    std::span<const NamespaceFunctionSymbol> functions,
    const ProjectMemberModel& members,
    const ProjectNameLookup& lookup)
{
    std::set<std::string, std::less<>> cppKeys;
    std::set<std::string, std::less<>> cKeys;
    for (const NamespaceFunctionSymbol& function : functions)
    {
        if (!function.cppHeaderLanguage.has_value())
        {
            continue;
        }
        std::set<std::string, std::less<>>& keys =
            *function.cppHeaderLanguage == interop::CppLanguageMode::Cpp ? cppKeys : cKeys;
        addCallbackTypes(function.declaredTypeKey, keys, 0);
        for (const MethodParameterSymbol& parameter : function.parameters)
        {
            addCallbackTypes(parameter.typeKey, keys, 0);
            addCallbackTypes(parameter.pointeeTypeKey, keys, 0);
        }
    }
    // A member of an imported record has the language of the session that observed the record.
    for (const ClassMemberSymbol& member : members.members())
    {
        if (!member.isCppExternal)
        {
            continue;
        }
        const CppImportedTypeDeclaration* owner = lookup.cppImportedType(member.declaringTypeOrdinal);
        if (owner == nullptr)
        {
            continue;
        }
        if (owner->origin == CppImportedTypeOrigin::CppRecord)
        {
            addMemberTypes(member, cppKeys);
        }
        else if (owner->origin == CppImportedTypeOrigin::CStruct ||
                 owner->origin == CppImportedTypeOrigin::CUnion)
        {
            addMemberTypes(member, cKeys);
        }
    }
    for (const std::string& key : cKeys)
    {
        cppKeys.erase(key);
    }
    return cppKeys;
}
}
