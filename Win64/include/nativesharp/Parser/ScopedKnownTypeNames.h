#pragma once

#include "nativesharp/Basic/SourceLocation.h"
#include "nativesharp/Parser/KnownTypeNameSet.h"

#include <cstdint>
#include <memory>
#include <string_view>
#include <utility>
#include <vector>

namespace nativesharp::parser
{
// Immutable after construction. Each interval is half-open and belongs to one source file.
// An enclosing interval remains visible in a nested interval; a sibling never contributes.
class ScopedKnownTypeNames final
{
public:
    struct Scope final
    {
        FileId file;
        std::uint32_t begin = 0;
        std::uint32_t end = 0;
        std::shared_ptr<const KnownTypeNameSet> baseNames;
        std::shared_ptr<const KnownTypeNameSet> overlayNames;
        std::shared_ptr<const KnownTypeNameSet> shadowedAliasHeads;

        Scope(FileId scopeFile, std::uint32_t scopeBegin, std::uint32_t scopeEnd, KnownTypeNameSet names)
            : file(scopeFile), begin(scopeBegin), end(scopeEnd),
              overlayNames(std::make_shared<const KnownTypeNameSet>(std::move(names)))
        {
        }

        Scope(FileId scopeFile, std::uint32_t scopeBegin, std::uint32_t scopeEnd,
              std::shared_ptr<const KnownTypeNameSet> sharedBase, std::shared_ptr<const KnownTypeNameSet> sharedOverlay,
              std::shared_ptr<const KnownTypeNameSet> sharedShadowedHeads = nullptr)
            : file(scopeFile), begin(scopeBegin), end(scopeEnd), baseNames(std::move(sharedBase)),
              overlayNames(std::move(sharedOverlay)), shadowedAliasHeads(std::move(sharedShadowedHeads))
        {
        }

        bool contains(std::string_view name) const noexcept
        {
            if (overlayNames && overlayNames->contains(name))
            {
                return true;
            }
            if (shadowedAliasHeads && !shadowedAliasHeads->empty())
            {
                const std::size_t dot = name.find('.');
                const std::string_view head = dot == std::string_view::npos ? name : name.substr(0, dot);
                if (shadowedAliasHeads->contains(head))
                {
                    return false;
                }
            }
            return baseNames && baseNames->contains(name);
        }
    };

    explicit ScopedKnownTypeNames(std::vector<Scope> scopes, bool effectiveScopes = false)
        : scopes_(std::move(scopes)), effectiveScopes_(effectiveScopes)
    {
    }

    bool contains(SourceLocation location, std::string_view name) const noexcept
    {
        if (!location.isValid() || name.empty())
        {
            return false;
        }
        const Scope* innermost = nullptr;
        for (const auto& scope : scopes_)
        {
            if (scope.file == location.fileId() && scope.begin <= location.offset() && location.offset() < scope.end)
            {
                if (!effectiveScopes_ && scope.contains(name))
                {
                    return true;
                }
                if (effectiveScopes_)
                {
                    innermost = &scope;
                }
            }
        }
        return innermost != nullptr && innermost->contains(name);
    }

private:
    std::vector<Scope> scopes_;
    bool effectiveScopes_ = false;
};
} // namespace nativesharp::parser
