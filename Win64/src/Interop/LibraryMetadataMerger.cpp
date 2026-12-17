#include "nativesharp/Interop/LibraryMetadataMerger.h"

#include <algorithm>
#include <cstdint>
#include <ranges>
#include <string_view>
#include <tuple>
#include <type_traits>
#include <utility>

namespace nativesharp::interop
{
namespace
{
template <typename T, typename Equal>
bool vectorEqual(const std::vector<T>& left, const std::vector<T>& right, Equal equal)
{
    return left.size() == right.size() && std::ranges::equal(left, right, std::move(equal));
}

bool equalField(const LibraryMetadataField& left, const LibraryMetadataField& right)
{
    return std::tie(left.name, left.typeKey, left.ownership, left.lifetimeName, left.offset, left.size, left.alignment,
                    left.flags, left.bitOffset, left.bitWidth, left.pointeeQualifiers) ==
           std::tie(right.name, right.typeKey, right.ownership, right.lifetimeName, right.offset, right.size,
                    right.alignment, right.flags, right.bitOffset, right.bitWidth, right.pointeeQualifiers);
}

bool equalType(const LibraryMetadataType& left, const LibraryMetadataType& right)
{
    const auto equalVariantCase = [](const LibraryMetadataVariantCase& a, const LibraryMetadataVariantCase& b)
    {
        return std::tie(a.name, a.payloadTypeKey) == std::tie(b.name, b.payloadTypeKey);
    };
    const auto equalAssociatedItem = [](const LibraryMetadataAssociatedItem& a, const LibraryMetadataAssociatedItem& b)
    {
        return std::tie(a.kind, a.name, a.typeKey, a.hasDefault, a.valueBits) ==
               std::tie(b.kind, b.name, b.typeKey, b.hasDefault, b.valueBits);
    };
    return std::tie(left.kind, left.accessibility, left.flags, left.identityKey, left.fullyQualifiedName,
                    left.baseTypeKey, left.interfaceTypeKeys, left.size, left.alignment, left.headerSize,
                    left.referenceSize, left.referenceAlignment, left.stableTypeId, left.enumUnderlyingTypeKey,
                    left.delegateFlags, left.delegateReturnTypeKey, left.delegateErrorTypeKey,
                    left.delegateParameterTypeKeys, left.delegateReturnDynamicTrait,
                    left.delegateParameterDynamicTraits, left.traitMethodSignatures, left.traitObjectFlags,
                    left.traitObjectWordCount, left.lifetimeParameters, left.lifetimeOutlivesConstraints,
                    left.dropGlueEntryName, left.delegateReferenceReturn, left.delegateReturnLifetimeName,
                    left.delegateParameterPassKinds, left.delegateParameterLifetimeNames,
                    left.delegateReturnPointeeQualifiers, left.delegateParameterPointeeQualifiers) ==
               std::tie(right.kind, right.accessibility, right.flags, right.identityKey, right.fullyQualifiedName,
                        right.baseTypeKey, right.interfaceTypeKeys, right.size, right.alignment, right.headerSize,
                        right.referenceSize, right.referenceAlignment, right.stableTypeId, right.enumUnderlyingTypeKey,
                        right.delegateFlags, right.delegateReturnTypeKey, right.delegateErrorTypeKey,
                        right.delegateParameterTypeKeys, right.delegateReturnDynamicTrait,
                        right.delegateParameterDynamicTraits, right.traitMethodSignatures, right.traitObjectFlags,
                        right.traitObjectWordCount, right.lifetimeParameters, right.lifetimeOutlivesConstraints,
                        right.dropGlueEntryName, right.delegateReferenceReturn, right.delegateReturnLifetimeName,
                        right.delegateParameterPassKinds, right.delegateParameterLifetimeNames,
                        right.delegateReturnPointeeQualifiers, right.delegateParameterPointeeQualifiers) &&
           vectorEqual(left.variantCases, right.variantCases, equalVariantCase) &&
           vectorEqual(left.associatedItems, right.associatedItems, equalAssociatedItem) &&
           vectorEqual(left.fields, right.fields, equalField);
}

bool equalParameter(const LibraryMetadataParameter& left, const LibraryMetadataParameter& right)
{
    return std::tie(left.name, left.typeKey, left.ownership, left.passKind, left.isParameterPack, left.isDynamicTrait,
                    left.lifetimeName, left.defaultValueKind, left.defaultValueFlags, left.defaultValueBits,
                    left.defaultValueText, left.ffiLengthParameter, left.ffiLengthParameterName,
                    left.ffiCallbackLifetime, left.pointeeQualifiers) ==
           std::tie(right.name, right.typeKey, right.ownership, right.passKind, right.isParameterPack,
                    right.isDynamicTrait, right.lifetimeName, right.defaultValueKind, right.defaultValueFlags,
                    right.defaultValueBits, right.defaultValueText, right.ffiLengthParameter,
                    right.ffiLengthParameterName, right.ffiCallbackLifetime, right.pointeeQualifiers);
}

bool equalMember(const LibraryMetadataMember& left, const LibraryMetadataMember& right)
{
    return std::tie(left.kind, left.accessibility, left.flags, left.declaringTypeKey, left.name, left.signatureKey,
                    left.declaredTypeKey, left.declaredErrorTypeKey, left.declaredOwnership, left.cAbiName,
                    left.mangledName, left.constantKind, left.constantBits, left.constantText, left.importDllName,
                    left.inlineSourceText, left.returnLifetimeName, left.lifetimeParameters,
                    left.lifetimeOutlivesConstraints, left.parameterEscapeSummary, left.pointerOutputObjectOrigins,
                    left.ffiUnwindPolicy, left.declaredPointeeQualifiers) ==
               std::tie(right.kind, right.accessibility, right.flags, right.declaringTypeKey, right.name,
                        right.signatureKey, right.declaredTypeKey, right.declaredErrorTypeKey, right.declaredOwnership,
                        right.cAbiName, right.mangledName, right.constantKind, right.constantBits, right.constantText,
                        right.importDllName, right.inlineSourceText, right.returnLifetimeName, right.lifetimeParameters,
                        right.lifetimeOutlivesConstraints, right.parameterEscapeSummary,
                        right.pointerOutputObjectOrigins, right.ffiUnwindPolicy, right.declaredPointeeQualifiers) &&
           vectorEqual(left.parameters, right.parameters, equalParameter);
}

bool equalNamespaceFunction(const LibraryMetadataNamespaceFunction& left, const LibraryMetadataNamespaceFunction& right)
{
    return std::tie(left.accessibility, left.flags, left.namespaceName, left.name, left.signatureKey,
                    left.declaredTypeKey, left.declaredErrorTypeKey, left.declaredOwnership, left.mangledName,
                    left.returnLifetimeName, left.lifetimeParameters, left.lifetimeOutlivesConstraints,
                    left.parameterEscapeSummary, left.declaredPointeeQualifiers) ==
               std::tie(right.accessibility, right.flags, right.namespaceName, right.name, right.signatureKey,
                        right.declaredTypeKey, right.declaredErrorTypeKey, right.declaredOwnership, right.mangledName,
                        right.returnLifetimeName, right.lifetimeParameters, right.lifetimeOutlivesConstraints,
                        right.parameterEscapeSummary, right.declaredPointeeQualifiers) &&
           vectorEqual(left.parameters, right.parameters, equalParameter);
}

bool equalNamespaceState(const LibraryMetadataNamespaceState& left, const LibraryMetadataNamespaceState& right)
{
    return std::tie(left.accessibility, left.flags, left.initializerKind, left.namespaceName, left.name,
                    left.declaredTypeKey, left.storageName, left.accessorName, left.initializerBits,
                    left.initializerText, left.declaredPointeeQualifiers) ==
           std::tie(right.accessibility, right.flags, right.initializerKind, right.namespaceName, right.name,
                    right.declaredTypeKey, right.storageName, right.accessorName, right.initializerBits,
                    right.initializerText, right.declaredPointeeQualifiers);
}

bool equalTemplate(const LibraryMetadataGenericTemplate& left, const LibraryMetadataGenericTemplate& right)
{
    const auto equalParameter = [](const LibraryMetadataGenericTemplate::ParameterContract& left,
                                   const LibraryMetadataGenericTemplate::ParameterContract& right)
    {
        return std::tie(left.name, left.kind, left.flags, left.constantTypeKey, left.equalityTypeKey,
                        left.associatedProjectionKey, left.typeConstraintKeys) ==
               std::tie(right.name, right.kind, right.flags, right.constantTypeKey, right.equalityTypeKey,
                        right.associatedProjectionKey, right.typeConstraintKeys);
    };
    return std::tie(left.kind, left.accessibility, left.canonicalKey, left.moduleName, left.namespaceName,
                    left.ownerName, left.name, left.parameters, left.sourceText, left.dependencies, left.sourceImports,
                    left.candidateReceiverTypeKeys, left.lifetimeParameters, left.lifetimeOutlivesConstraints) ==
               std::tie(right.kind, right.accessibility, right.canonicalKey, right.moduleName, right.namespaceName,
                        right.ownerName, right.name, right.parameters, right.sourceText, right.dependencies,
                        right.sourceImports, right.candidateReceiverTypeKeys, right.lifetimeParameters,
                        right.lifetimeOutlivesConstraints) &&
           vectorEqual(left.parameterContracts, right.parameterContracts, equalParameter);
}

bool equalSpecialization(const LibraryMetadataGenericSpecialization& left,
                         const LibraryMetadataGenericSpecialization& right)
{
    return std::tie(left.kind, left.templateKey, left.specializationKey, left.specializedName, left.typeArguments) ==
           std::tie(right.kind, right.templateKey, right.specializationKey, right.specializedName, right.typeArguments);
}

bool equalDispatchInterface(const LibraryMetadataDispatchInterface& left, const LibraryMetadataDispatchInterface& right)
{
    return std::tie(left.interfaceTypeKey, left.stableInterfaceTypeId, left.methodTableName, left.interfaceSignatures,
                    left.implementationSignatures, left.calleeNames) ==
           std::tie(right.interfaceTypeKey, right.stableInterfaceTypeId, right.methodTableName,
                    right.interfaceSignatures, right.implementationSignatures, right.calleeNames);
}

bool equalDispatch(const LibraryMetadataDispatch& left, const LibraryMetadataDispatch& right)
{
    return std::tie(left.typeKey, left.stableTypeId, left.descriptorName, left.descriptorAccessorName, left.vtableName,
                    left.destructionEntryName, left.slotSignatures, left.slotCalleeNames) ==
               std::tie(right.typeKey, right.stableTypeId, right.descriptorName, right.descriptorAccessorName,
                        right.vtableName, right.destructionEntryName, right.slotSignatures, right.slotCalleeNames) &&
           vectorEqual(left.interfaces, right.interfaces, equalDispatchInterface);
}

bool equalExport(const LibraryMetadataExport& left, const LibraryMetadataExport& right)
{
    return std::tie(left.cAbiName, left.declaringTypeKey, left.returnTypeKey, left.parameterTypeKeys,
                    left.nativeMangledName) == std::tie(right.cAbiName, right.declaringTypeKey, right.returnTypeKey,
                                                        right.parameterTypeKeys, right.nativeMangledName);
}

bool equalBinaryDependency(const LibraryMetadataBinaryDependency& left, const LibraryMetadataBinaryDependency& right)
{
    return std::tie(left.moduleName, left.libraryFileName, left.metadataFileName, left.runtimeFileName,
                    left.abiFingerprint) == std::tie(right.moduleName, right.libraryFileName, right.metadataFileName,
                                                     right.runtimeFileName, right.abiFingerprint);
}

bool equalPlatformImport(const LibraryMetadataPlatformImport& left, const LibraryMetadataPlatformImport& right)
{
    return std::tie(left.dllName, left.symbolName) == std::tie(right.dllName, right.symbolName);
}

bool sameHeader(const LibraryMetadata& left, const LibraryMetadata& right)
{
    return std::tie(left.targetId, left.pointerSize, left.pointerAlignment, left.moduleName, left.targetTriple,
                    left.nativeAbiMajor, left.nativeAbiMinor, left.runtimeAbiMajor, left.runtimeAbiMinor,
                    left.manglingAbiVersion, left.objectAbiVersion, left.delegateAbiVersion, left.exceptionAbiVersion,
                    left.managedDelegateCellSize, left.languageFeatureFlags) ==
           std::tie(right.targetId, right.pointerSize, right.pointerAlignment, right.moduleName, right.targetTriple,
                    right.nativeAbiMajor, right.nativeAbiMinor, right.runtimeAbiMajor, right.runtimeAbiMinor,
                    right.manglingAbiVersion, right.objectAbiVersion, right.delegateAbiVersion,
                    right.exceptionAbiVersion, right.managedDelegateCellSize, right.languageFeatureFlags);
}

/// Sorts records by a key built by value (a concatenation) and drops equal duplicates; reports a
/// conflict when two records share a key but differ. Each key is built once per record instead
/// of twice per comparison: std::sort runs over (key, record) pairs and compares only the keys,
/// so its comparisons, and with them the order of records with equal keys, are those of sorting
/// the records with key(). The neighbour test and the error text use the same key.
template <typename Record, typename Key, typename Equal>
bool canonicalizeByBuiltKey(std::vector<Record>& records, Key key, Equal equal, std::string_view category,
                            std::string& error)
{
    std::vector<std::pair<std::string, Record>> keyed;
    keyed.reserve(records.size());
    for (Record& record : records)
    {
        std::string recordKey = key(record);
        keyed.emplace_back(std::move(recordKey), std::move(record));
    }
    std::sort(keyed.begin(), keyed.end(),
              [](const auto& left, const auto& right)
              {
                  return left.first < right.first;
              });
    std::vector<Record> canonical;
    canonical.reserve(keyed.size());
    const std::string* canonicalKey = nullptr;
    for (auto& [recordKey, record] : keyed)
    {
        if (canonicalKey == nullptr || *canonicalKey != recordKey)
        {
            canonical.push_back(std::move(record));
            canonicalKey = &recordKey;
            continue;
        }
        if (!equal(canonical.back(), record))
        {
            error = "NSMETA merge conflict for " + std::string(category) + " '" + recordKey + "'";
            return false;
        }
    }
    records = std::move(canonical);
    return true;
}

template <typename Record, typename Key, typename Equal>
bool canonicalize(std::vector<Record>& records, Key key, Equal equal, std::string_view category, std::string& error)
{
    // Keys built by value are precomputed; keys that are references to a field cost nothing
    // per comparison and keep the original path.
    if constexpr (!std::is_reference_v<std::invoke_result_t<Key&, const Record&>>)
    {
        return canonicalizeByBuiltKey(records, key, equal, category, error);
    }
    std::sort(records.begin(), records.end(),
              [&](const Record& left, const Record& right)
              {
                  return key(left) < key(right);
              });
    std::vector<Record> canonical;
    canonical.reserve(records.size());
    for (Record& record : records)
    {
        if (canonical.empty() || key(canonical.back()) != key(record))
        {
            canonical.push_back(std::move(record));
            continue;
        }
        if (!equal(canonical.back(), record))
        {
            error = "NSMETA merge conflict for " + std::string(category) + " '" + std::string(key(record)) + "'";
            return false;
        }
    }
    records = std::move(canonical);
    return true;
}

void canonicalizeStrings(std::vector<std::string>& values)
{
    std::sort(values.begin(), values.end());
    values.erase(std::unique(values.begin(), values.end()), values.end());
}

bool canonicalizeNestedRecords(LibraryMetadata& metadata, std::string& error)
{
    for (LibraryMetadataType& type : metadata.types)
    {
        canonicalizeStrings(type.interfaceTypeKeys);
        std::sort(type.associatedItems.begin(), type.associatedItems.end(),
                  [](const auto& left, const auto& right)
                  {
                      return std::tie(left.name, left.kind) < std::tie(right.name, right.kind);
                  });
        std::sort(type.fields.begin(), type.fields.end(),
                  [](const auto& left, const auto& right)
                  {
                      return std::tie(left.offset, left.name, left.typeKey) <
                             std::tie(right.offset, right.name, right.typeKey);
                  });
    }
    for (LibraryMetadataGenericTemplate& generic : metadata.genericTemplates)
    {
        canonicalizeStrings(generic.dependencies);
    }
    for (LibraryMetadataDispatch& dispatch : metadata.dispatchTables)
    {
        if (!canonicalize(
                dispatch.interfaces,
                [](const auto& item) -> const std::string&
                {
                    return item.interfaceTypeKey;
                },
                equalDispatchInterface, "dispatch interface", error))
        {
            return false;
        }
    }
    canonicalizeStrings(metadata.externalTypeKeys);
    canonicalizeStrings(metadata.sourceNamespaces);
    canonicalizeStrings(metadata.trivialCleanupRootTypeKeys);
    canonicalizeStrings(metadata.nonEscapingLifecycleTypeKeys);
    canonicalizeStrings(metadata.identitySafeLifecycleTypeKeys);
    return true;
}

bool canonicalizeDeclarationRecords(LibraryMetadata& metadata, std::string& error)
{
    if (!canonicalize(
            metadata.types,
            [](const auto& item) -> const std::string&
            {
                return item.identityKey;
            },
            equalType, "type", error))
    {
        return false;
    }
    return true;
}

bool canonicalizeGenericRecords(LibraryMetadata& metadata, std::string& error)
{
    if (!canonicalize(
            metadata.members,
            [](const auto& item)
            {
                return item.declaringTypeKey + "\n" + std::to_string(item.kind) + "\n" + item.signatureKey + "\n" +
                       item.name;
            },
            equalMember, "member", error))
    {
        return false;
    }
    if (!canonicalize(
            metadata.namespaceFunctions,
            [](const auto& item)
            {
                return item.namespaceName + std::string(1, static_cast<char>(31)) + item.signatureKey;
            },
            equalNamespaceFunction, "namespace function", error))
    {
        return false;
    }
    if (!canonicalize(
            metadata.namespaceStates,
            [](const auto& item)
            {
                return item.namespaceName + std::string(1, static_cast<char>(31)) + item.name;
            },
            equalNamespaceState, "namespace state", error))
    {
        return false;
    }
    if (!canonicalize(
            metadata.genericTemplates,
            [](const auto& item) -> const std::string&
            {
                return item.canonicalKey;
            },
            equalTemplate, "generic template", error))
    {
        return false;
    }
    if (!canonicalize(
            metadata.genericSpecializations,
            [](const auto& item) -> const std::string&
            {
                return item.specializationKey;
            },
            equalSpecialization, "generic specialization", error))
    {
        return false;
    }
    if (!canonicalize(
            metadata.dispatchTables,
            [](const auto& item) -> const std::string&
            {
                return item.typeKey;
            },
            equalDispatch, "dispatch table", error))
    {
        return false;
    }
    if (!canonicalize(
            metadata.exports,
            [](const auto& item) -> const std::string&
            {
                return item.cAbiName;
            },
            equalExport, "C ABI export", error))
    {
        return false;
    }
    return true;
}

bool canonicalizeDependencyRecords(LibraryMetadata& metadata, std::string& error)
{
    if (!canonicalize(
            metadata.binaryDependencies,
            [](const auto& item) -> const std::string&
            {
                return item.moduleName;
            },
            equalBinaryDependency, "binary dependency", error))
    {
        return false;
    }
    return canonicalize(
        metadata.platformImports,
        [](const auto& item)
        {
            return item.dllName + "\n" + item.symbolName;
        },
        equalPlatformImport, "platform import", error);
}

bool canonicalizeModel(LibraryMetadata& metadata, std::string& error)
{
    return canonicalizeNestedRecords(metadata, error) && canonicalizeDeclarationRecords(metadata, error) &&
           canonicalizeGenericRecords(metadata, error) && canonicalizeDependencyRecords(metadata, error);
}

template <typename Record> void append(std::vector<Record>& destination, const std::vector<Record>& source)
{
    destination.insert(destination.end(), source.begin(), source.end());
}
} // namespace

bool LibraryMetadataMerger::merge(std::span<const LibraryMetadata> fragments, LibraryMetadata& merged,
                                  std::string& error) const
{
    error.clear();
    if (fragments.empty())
    {
        error = "NSMETA merge requires at least one fragment";
        return false;
    }

    LibraryMetadata candidate = fragments.front();
    candidate.abiFingerprint = {};
    candidate.types.clear();
    candidate.members.clear();
    candidate.namespaceFunctions.clear();
    candidate.namespaceStates.clear();
    candidate.genericTemplates.clear();
    candidate.genericSpecializations.clear();
    candidate.externalTypeKeys.clear();
    candidate.sourceNamespaces.clear();
    candidate.trivialCleanupRootTypeKeys.clear();
    candidate.nonEscapingLifecycleTypeKeys.clear();
    candidate.identitySafeLifecycleTypeKeys.clear();
    candidate.dispatchTables.clear();
    candidate.exports.clear();
    candidate.binaryDependencies.clear();
    candidate.cppBinaryDependencies.clear();
    candidate.cppCRecordCatalog.clear();
    candidate.platformImports.clear();

    for (std::size_t ordinal = 0; ordinal < fragments.size(); ++ordinal)
    {
        const LibraryMetadata& fragment = fragments[ordinal];
        if (!sameHeader(fragments.front(), fragment))
        {
            error = "NSMETA fragment " + std::to_string(ordinal) + " has a header incompatible with module '" +
                    fragments.front().moduleName + "'";
            return false;
        }
        append(candidate.types, fragment.types);
        append(candidate.members, fragment.members);
        append(candidate.namespaceFunctions, fragment.namespaceFunctions);
        append(candidate.namespaceStates, fragment.namespaceStates);
        append(candidate.genericTemplates, fragment.genericTemplates);
        append(candidate.genericSpecializations, fragment.genericSpecializations);
        append(candidate.externalTypeKeys, fragment.externalTypeKeys);
        append(candidate.sourceNamespaces, fragment.sourceNamespaces);
        append(candidate.trivialCleanupRootTypeKeys, fragment.trivialCleanupRootTypeKeys);
        append(candidate.nonEscapingLifecycleTypeKeys, fragment.nonEscapingLifecycleTypeKeys);
        append(candidate.identitySafeLifecycleTypeKeys, fragment.identitySafeLifecycleTypeKeys);
        append(candidate.dispatchTables, fragment.dispatchTables);
        append(candidate.exports, fragment.exports);
        append(candidate.binaryDependencies, fragment.binaryDependencies);
        if (!fragment.cppBinaryDependencies.empty())
        {
            if (!candidate.cppBinaryDependencies.empty() &&
                candidate.cppBinaryDependencies != fragment.cppBinaryDependencies)
            {
                error = "NSMETA fragments disagree on ordered C/C++ binary dependencies";
                return false;
            }
            candidate.cppBinaryDependencies = fragment.cppBinaryDependencies;
        }
        if (!fragment.cppCRecordCatalog.empty())
        {
            if (!candidate.cppCRecordCatalog.empty() && candidate.cppCRecordCatalog != fragment.cppCRecordCatalog)
            {
                error = "NSMETA fragments disagree on C record catalogue";
                return false;
            }
            candidate.cppCRecordCatalog = fragment.cppCRecordCatalog;
        }
        append(candidate.platformImports, fragment.platformImports);
        // EN: LKF-410: the candidate starts as a copy of the first fragment, so later fragments add their
        //     trait implementations; a repeated one must match, a different one under the same key is a
        //     conflict.
        // ES: LKF-410: el candidato parte como copia del primer fragmento, así que los posteriores añaden sus
        //     implementaciones de trait; una repetida debe coincidir y una distinta con la misma clave es un
        //     conflicto.
        if (ordinal == 0)
        {
            continue;
        }
        for (const LibraryMetadataTraitImpl& impl : fragment.traitImpls)
        {
            const auto existing = std::find_if(candidate.traitImpls.begin(), candidate.traitImpls.end(),
                                               [&](const LibraryMetadataTraitImpl& known)
                                               {
                                                   return known.targetTypeKey == impl.targetTypeKey &&
                                                          known.traitTypeKey == impl.traitTypeKey;
                                               });
            if (existing == candidate.traitImpls.end())
            {
                candidate.traitImpls.push_back(impl);
                continue;
            }
            if (!vectorEqual(existing->methods, impl.methods, equalMember))
            {
                error = "NSMETA fragments disagree on the implementation of '" + impl.traitTypeKey + "' for '" +
                        impl.targetTypeKey + "'";
                return false;
            }
        }
    }
    if (!canonicalizeModel(candidate, error))
    {
        return false;
    }
    merged = std::move(candidate);
    return true;
}
} // namespace nativesharp::interop
