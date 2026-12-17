#pragma once

#include "nativesharp/Frontend/LexicalNamespaceEnvironment.h"
#include "nativesharp/Frontend/QualifiedNameLadder.h"
#include "nativesharp/Parser/ScopedKnownTypeNames.h"

#include <algorithm>
#include <memory>
#include <optional>
#include <span>
#include <string>
#include <string_view>
#include <unordered_map>
#include <unordered_set>
#include <utility>
#include <vector>

namespace nativesharp::frontend
{
struct CppScopedNameIndex final
{
    std::shared_ptr<const parser::KnownTypeNameSet> allQualifiedTypes;
    std::unordered_set<std::string> visibleNamespaces;
    std::unordered_map<std::string, std::vector<std::string>> suffixesByPrefix;
};

struct CppScopeOverlayEntry final
{
    std::shared_ptr<const parser::KnownTypeNameSet> overlayNames;
    std::shared_ptr<const parser::KnownTypeNameSet> shadowedAliasHeads;
};

struct CppScopeOverlayKey final
{
    std::size_t projectOrdinal = 0;
    std::vector<std::string> namespaceSegments;
    std::vector<std::string> importedNamespaces;
    std::vector<std::pair<std::string, std::string>> namespaceAliases;
    std::vector<std::string> typeAliases;

    bool operator==(const CppScopeOverlayKey&) const = default;
};

struct CppScopeOverlayKeyHash final
{
    std::size_t operator()(const CppScopeOverlayKey& key) const noexcept
    {
        std::size_t h = std::hash<std::size_t>{}(key.projectOrdinal);
        auto mix = [&](std::string_view value)
        {
            h ^= std::hash<std::string_view>{}(value) + 0x9e3779b97f4a7c15ULL + (h << 6) + (h >> 2);
        };
        auto mixMarker = [&](std::size_t marker)
        {
            h ^= std::hash<std::size_t>{}(marker) + 0x9e3779b97f4a7c15ULL + (h << 6) + (h >> 2);
        };
        mixMarker(key.namespaceSegments.size());
        for (const auto& s : key.namespaceSegments)
        {
            mix(s);
        }
        mixMarker(key.importedNamespaces.size());
        for (const auto& s : key.importedNamespaces)
        {
            mix(s);
        }
        mixMarker(key.namespaceAliases.size());
        for (const auto& [k, v] : key.namespaceAliases)
        {
            mix(k);
            mix(v);
        }
        mixMarker(key.typeAliases.size());
        for (const auto& s : key.typeAliases)
        {
            mix(s);
        }
        return h;
    }
};

using CppScopeOverlayCache = std::unordered_map<CppScopeOverlayKey, CppScopeOverlayEntry, CppScopeOverlayKeyHash>;

inline std::optional<CppScopedNameIndex> buildCppScopedNameIndex(std::span<const std::string> visibleNamespaces,
                                                                 std::span<const std::string> cppTypeNames)
{
    CppScopedNameIndex index;
    auto allTypes = std::make_shared<parser::KnownTypeNameSet>();
    allTypes->reserve(cppTypeNames.size());
    for (const auto& type : cppTypeNames)
    {
        if (type.empty() || type.front() == '.' || type.back() == '.' || type.find("..") != std::string::npos)
        {
            return std::nullopt;
        }
        if (!allTypes->insert(type).second)
        {
            continue;
        }
        for (std::size_t dot = type.find('.'); dot != std::string::npos; dot = type.find('.', dot + 1))
        {
            index.suffixesByPrefix[type.substr(0, dot)].push_back(type.substr(dot + 1));
        }
    }
    index.allQualifiedTypes = std::move(allTypes);
    index.visibleNamespaces.reserve(visibleNamespaces.size());
    index.visibleNamespaces.insert(visibleNamespaces.begin(), visibleNamespaces.end());
    return index;
}

inline CppScopeOverlayEntry buildCppScopeOverlay(const CppScopedNameIndex& index,
                                                 std::span<const std::string> namespaceSegments,
                                                 std::span<const std::string> importedNamespaces,
                                                 const std::unordered_map<std::string, std::string>& namespaceAliases,
                                                 const std::unordered_set<std::string>& typeAliases)
{
    std::vector<std::string> visiblePrefixes;
    visiblePrefixes.reserve(namespaceSegments.size() + importedNamespaces.size());
    std::string lexicalPrefix;
    for (const auto& segment : namespaceSegments)
    {
        if (!lexicalPrefix.empty())
        {
            lexicalPrefix.push_back('.');
        }
        lexicalPrefix += segment;
        visiblePrefixes.push_back(lexicalPrefix);
    }
    for (const auto& imported : importedNamespaces)
    {
        if (!imported.empty())
        {
            visiblePrefixes.push_back(imported);
        }
    }

    auto overlay = std::make_shared<parser::KnownTypeNameSet>();
    std::shared_ptr<parser::KnownTypeNameSet> shadowedHeads;
    if (!namespaceAliases.empty())
    {
        shadowedHeads = std::make_shared<parser::KnownTypeNameSet>();
        shadowedHeads->reserve(namespaceAliases.size());
        for (const auto& [alias, target] : namespaceAliases)
        {
            (void)target;
            shadowedHeads->insert(alias);
        }
    }

    auto firstSeg = [](std::string_view value) -> std::string_view
    {
        const std::size_t dot = value.find('.');
        return dot == std::string_view::npos ? value : value.substr(0, dot);
    };

    for (const auto& alias : typeAliases)
    {
        overlay->insert(alias);
    }

    for (const auto& prefix : visiblePrefixes)
    {
        const auto found = index.suffixesByPrefix.find(prefix);
        if (found == index.suffixesByPrefix.end())
        {
            continue;
        }
        for (const auto& suffix : found->second)
        {
            if (shadowedHeads && shadowedHeads->contains(firstSeg(suffix)))
            {
                continue;
            }
            overlay->insert(suffix);
        }
    }

    for (const auto& [alias, target] : namespaceAliases)
    {
        auto addAliasSuffixes = [&](const std::string& lookupPrefix)
        {
            const auto found = index.suffixesByPrefix.find(lookupPrefix);
            if (found == index.suffixesByPrefix.end())
            {
                return;
            }
            for (const auto& suffix : found->second)
            {
                std::string combined;
                combined.reserve(alias.size() + 1 + suffix.size());
                combined.append(alias);
                combined.push_back('.');
                combined.append(suffix);
                overlay->insert(std::move(combined));
            }
        };
        addAliasSuffixes(target);
        if (index.allQualifiedTypes && index.allQualifiedTypes->contains(target))
        {
            overlay->insert(alias);
        }
        for (const auto& prefix : visiblePrefixes)
        {
            std::string prefixedTarget;
            prefixedTarget.reserve(prefix.size() + 1 + target.size());
            prefixedTarget.append(prefix);
            prefixedTarget.push_back('.');
            prefixedTarget.append(target);
            addAliasSuffixes(prefixedTarget);
            if (index.allQualifiedTypes && index.allQualifiedTypes->contains(prefixedTarget))
            {
                overlay->insert(alias);
            }
        }
    }

    CppScopeOverlayEntry entry;
    if (!overlay->empty())
    {
        entry.overlayNames = std::move(overlay);
    }
    if (shadowedHeads && !shadowedHeads->empty())
    {
        entry.shadowedAliasHeads = std::move(shadowedHeads);
    }
    return entry;
}

inline std::optional<parser::ScopedKnownTypeNames>
cppScopedTypeNamesFromIndex(std::size_t projectOrdinal, std::span<const parser::LexicalNamespaceScope> scopes,
                            std::span<const std::string> visibleNamespaces, const CppScopedNameIndex& index,
                            CppScopeOverlayCache* overlayCache = nullptr)
{
    const auto environments = lexicalNamespaceEnvironments(scopes, visibleNamespaces);
    if (!environments)
    {
        return std::nullopt;
    }
    for (const auto& environment : *environments)
    {
        if (!environment.unresolvedNamespaces.empty() || !environment.unsupportedDirectives.empty())
        {
            return std::nullopt;
        }
    }

    std::vector<parser::ScopedKnownTypeNames::Scope> result;
    result.reserve(scopes.size());
    for (std::size_t i = 0; i < scopes.size(); ++i)
    {
        const auto& scope = scopes[i];
        std::unordered_map<std::string, std::string> namespaceAliases;
        std::unordered_set<std::string> typeAliases;
        for (const auto& alias : (*environments)[i].aliases)
        {
            if (alias.directive.explicitTypeSyntax)
            {
                typeAliases.insert(alias.directive.alias);
                continue;
            }
            std::string target;
            for (const auto& part : alias.directive.target)
            {
                if (!target.empty())
                {
                    target.push_back('.');
                }
                target += part;
            }
            const auto namespaceTarget =
                resolveQualifiedNamespaceTarget(alias.declarationNamespace, target,
                                                [&](const std::string& candidate)
                                                {
                                                    return index.visibleNamespaces.contains(candidate);
                                                });
            if (namespaceTarget || namespaceAliases.contains(target))
            {
                namespaceAliases[alias.directive.alias] = target;
                continue;
            }
            bool typeTarget = typeAliases.contains(target);
            QualifiedNameSite declarationSite;
            declarationSite.namespaceSegments = alias.declarationNamespace;
            declarationSite.importedNamespaces = alias.declarationImports;
            declarationSite.aliases = &namespaceAliases;
            for (const auto& rung : qualifiedNameLadder(declarationSite, target))
            {
                for (const auto& candidate : rung.spellings)
                {
                    typeTarget |= index.allQualifiedTypes && index.allQualifiedTypes->contains(candidate);
                }
            }
            if (!typeTarget)
            {
                continue;
            }
            typeAliases.insert(alias.directive.alias);
        }

        CppScopeOverlayEntry entry;
        if (overlayCache != nullptr)
        {
            CppScopeOverlayKey key;
            key.projectOrdinal = projectOrdinal;
            key.namespaceSegments = scope.namespaceSegments;
            key.importedNamespaces = (*environments)[i].importedNamespaces;
            std::sort(key.importedNamespaces.begin(), key.importedNamespaces.end());
            key.importedNamespaces.erase(std::unique(key.importedNamespaces.begin(), key.importedNamespaces.end()),
                                         key.importedNamespaces.end());
            key.namespaceAliases.reserve(namespaceAliases.size());
            for (const auto& kv : namespaceAliases)
            {
                key.namespaceAliases.push_back(kv);
            }
            std::sort(key.namespaceAliases.begin(), key.namespaceAliases.end());
            key.typeAliases.assign(typeAliases.begin(), typeAliases.end());
            std::sort(key.typeAliases.begin(), key.typeAliases.end());

            const auto cached = overlayCache->find(key);
            if (cached != overlayCache->end())
            {
                entry = cached->second;
            }
            else
            {
                entry = buildCppScopeOverlay(index, scope.namespaceSegments, (*environments)[i].importedNamespaces,
                                             namespaceAliases, typeAliases);
                overlayCache->emplace(std::move(key), entry);
            }
        }
        else
        {
            entry = buildCppScopeOverlay(index, scope.namespaceSegments, (*environments)[i].importedNamespaces,
                                         namespaceAliases, typeAliases);
        }

        result.emplace_back(scope.file, scope.begin, scope.end, index.allQualifiedTypes, std::move(entry.overlayNames),
                            std::move(entry.shadowedAliasHeads));
    }
    return parser::ScopedKnownTypeNames(std::move(result), true);
}

// Experimental: the caller supplies C++ type spellings and the complete set of namespaces
// visible to the source unit. Some native aliases and other complex using syntax remain unresolved.
inline std::optional<parser::ScopedKnownTypeNames>
cppScopedTypeNames(std::span<const parser::LexicalNamespaceScope> scopes,
                   std::span<const std::string> visibleNamespaces, std::span<const std::string> cppTypeNames)
{
    const auto index = buildCppScopedNameIndex(visibleNamespaces, cppTypeNames);
    if (!index)
    {
        return std::nullopt;
    }
    return cppScopedTypeNamesFromIndex(0, scopes, visibleNamespaces, *index, nullptr);
}
} // namespace nativesharp::frontend
