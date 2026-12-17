#pragma once

#include "nativesharp/Frontend/CppAliasEnumType.h"
#include "nativesharp/Frontend/ProjectNameLookup.h"
#include "nativesharp/Interop/CppScalarTypeMapping.h"
#include "nativesharp/Interop/CppEnumDeclaration.h"

#include <span>

namespace nativesharp::interop
{
// EN: T10-005. The trailing qualifiers named by containingRecords are records: the enum becomes a nested type
//     of the last one, as an enum declared in a NativeSharp class. The rest are namespaces.
// ES: T10-005. Los calificadores finales que nombra containingRecords son records: el enum pasa a ser un
//     tipo anidado del ultimo, como un enum declarado en una clase NativeSharp. El resto son namespaces.
inline std::optional<compilation::TypeIdentity> splitCppEnumQualifiers(std::vector<std::string> qualifiers,
                                                                       std::span<const std::string> containingRecords,
                                                                       std::string name, std::string_view moduleName)
{
    if (containingRecords.size() > qualifiers.size())
    {
        return std::nullopt;
    }
    const auto first = qualifiers.size() - containingRecords.size();
    std::vector<compilation::TypeNameSegment> containing;
    for (std::size_t i = 0; i < containingRecords.size(); ++i)
    {
        if (qualifiers[first + i] != containingRecords[i])
        {
            return std::nullopt;
        }
        containing.push_back({containingRecords[i], 0});
    }
    qualifiers.resize(first);
    compilation::TypeIdentity identity(std::string(moduleName), std::move(qualifiers), std::move(containing),
                                       std::move(name));
    if (!identity.isValid())
    {
        return std::nullopt;
    }
    return identity;
}

inline std::optional<compilation::TypeIdentity> projectCppEnumDeclarationIdentity(const CppEnumDeclaration& value,
                                                                                  std::string_view moduleName)
{
    std::vector<std::string> namespaces;
    if (value.isCxx)
    {
        const auto suffix = value.qualifiedName.rfind("::");
        if ((suffix == std::string::npos && value.qualifiedName != value.name) ||
            (suffix != std::string::npos && value.qualifiedName.substr(suffix + 2) != value.name))
        {
            return std::nullopt;
        }
        std::size_t begin = 0;
        while (suffix != std::string::npos && begin < suffix)
        {
            const auto end = value.qualifiedName.find("::", begin);
            if (end == std::string::npos || end > suffix || end == begin)
            {
                return std::nullopt;
            }
            namespaces.push_back(value.qualifiedName.substr(begin, end - begin));
            begin = end + 2;
        }
        if (suffix != std::string::npos && namespaces.empty())
        {
            return std::nullopt;
        }
    }
    else if (!value.containingRecords.empty())
    {
        return std::nullopt;
    }
    return splitCppEnumQualifiers(std::move(namespaces), value.containingRecords, value.name, moduleName);
}

inline std::optional<compilation::TypeIdentity> projectCppEnumTypeIdentity(const CppType& type,
                                                                           std::string_view moduleName)
{
    const auto enumeration = frontend::cppAliasEnumType(type);
    if (!enumeration || enumeration->pointerDepth || moduleName.empty())
    {
        return std::nullopt;
    }
    const auto last = enumeration->name.rfind('.');
    std::vector<std::string> namespaces;
    std::size_t begin = 0;
    while (last != std::string::npos && begin < last)
    {
        const auto end = enumeration->name.find('.', begin);
        if (end == std::string::npos || end > last || end == begin)
        {
            return std::nullopt;
        }
        namespaces.push_back(enumeration->name.substr(begin, end - begin));
        begin = end + 1;
    }
    const std::string name = last == std::string::npos ? enumeration->name : enumeration->name.substr(last + 1);
    const CppType* current = &type;
    while (current->kind == CppTypeKind::Pointer && current->element)
    {
        current = current->element.get();
    }
    const std::vector<std::string> noRecords;
    const auto& records = current->enumIdentity ? current->enumIdentity->containingRecords : noRecords;
    return splitCppEnumQualifiers(std::move(namespaces), records, name, moduleName);
}

// Map only an enum whose imported declaration agrees with Clang's representation.
inline std::optional<CppScalarTypeMapping> projectCppSemanticEnumType(const CppType& type, std::size_t projectOrdinal,
                                                                      std::string_view moduleName,
                                                                      const frontend::ProjectNameLookup* lookup)
{
    if (!lookup || type.kind != CppTypeKind::Enumeration || type.isVolatile || moduleName.empty())
    {
        return std::nullopt;
    }
    CppType unqualified = type;
    unqualified.isConst = false;
    const auto enumeration = frontend::cppAliasEnumType(unqualified);
    // EN: L-101. The C++ mirror of a NativeSharp enum (`__nsc::<module>::<namespace>::<containing types>::Name`)
    //     maps to that enum; the split of the trailing namespaces that names a mirrored type gives its containing
    //     types, as for a struct mirror.
    // ES: L-101. El espejo C++ de un enum NativeSharp corresponde a ese enum; la division de los ultimos namespaces
    //     que nombra un tipo espejado da sus tipos contenedores, como para un espejo de struct.
    if (enumeration && enumeration->pointerDepth == 0 &&
        enumeration->name.starts_with(std::string(cppNativeStructNamespace) + "."))
    {
        std::vector<std::string> segments;
        std::size_t begin = 0;
        while (true)
        {
            const auto end = enumeration->name.find('.', begin);
            segments.push_back(enumeration->name.substr(begin, end == std::string::npos ? end : end - begin));
            if (end == std::string::npos)
            {
                break;
            }
            begin = end + 1;
        }
        if (segments.size() < 3)
        {
            return std::nullopt;
        }
        const std::string name = segments.back();
        segments.pop_back();
        for (std::size_t split = segments.size(); split >= 2; --split)
        {
            std::vector<compilation::TypeNameSegment> containing;
            for (std::size_t at = split; at < segments.size(); ++at)
            {
                containing.push_back({segments[at], 0});
            }
            compilation::TypeIdentity mirror(
                segments[1],
                std::vector<std::string>(segments.begin() + 2, segments.begin() + static_cast<std::ptrdiff_t>(split)),
                std::move(containing), name);
            if (mirror.isValid() && lookup->typeOrdinalForIdentity(mirror.key()) &&
                lookup->isCppNativeMirrorType(mirror.key()))
            {
                return CppScalarTypeMapping{"type:" + mirror.key(), type.canonicalSpelling, type.isConst, false};
            }
        }
        return std::nullopt;
    }
    const auto identity = projectCppEnumTypeIdentity(unqualified, moduleName);
    if (!enumeration || !identity)
    {
        return std::nullopt;
    }
    const auto ordinal = lookup->typeOrdinalForIdentity(identity->key());
    const auto* imported = ordinal ? lookup->cppImportedType(*ordinal) : nullptr;
    const bool reconciled = lookup->isReconciledCppTypeIdentity(identity->key());
    if (!imported || (!reconciled && imported->projectOrdinal != projectOrdinal) || !imported->enumBase ||
        (!identity->namespaceSegments().empty() && imported->origin != frontend::CppImportedTypeOrigin::CppEnum) ||
        (type.enumIdentity && type.enumIdentity->clangUsr && imported->clangUsr &&
         type.enumIdentity->clangUsr != imported->clangUsr) ||
        !imported->deferredImportError.empty() || imported->enumBase->token != enumeration->base.token ||
        !imported->objectLayout || !type.sizeBits || *type.sizeBits % 8 ||
        *type.sizeBits / 8 != imported->objectLayout->sizeBytes || !type.alignmentBits || *type.alignmentBits % 8 ||
        *type.alignmentBits / 8 != imported->objectLayout->alignmentBytes)
    {
        return std::nullopt;
    }
    return CppScalarTypeMapping{"type:" + imported->identity.key(), type.canonicalSpelling, type.isConst, false};
}
} // namespace nativesharp::interop
