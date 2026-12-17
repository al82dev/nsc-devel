#pragma once

#include "nativesharp/Compilation/ProjectGraph.h"
#include "nativesharp/Compilation/ProjectLoadOptions.h"
#include "nativesharp/Frontend/ProjectSyntaxUnit.h"
#include "nativesharp/Frontend/TemplateParseCache.h"
#include "nativesharp/Source/SourceFile.h"

#include <functional>
#include <memory>
#include <span>
#include <string>
#include <vector>

namespace nativesharp::frontend::internal
{
// Each worker writes only its own slot. The coordinator publishes the current
// membership after the parse barrier. A previous membership never grants a hit.
class SourceSyntaxCache final
{
public:
    // Below this size a normal parse is cheaper than a pair of disk reads.
    static constexpr std::size_t minimumTokens = 1024;
    void initialize(const std::filesystem::path& root, std::size_t unitCount, const compilation::ProjectGraph& graph,
                    const compilation::ProjectLoadOptions& options,
                    std::span<const std::shared_ptr<const parser::KnownTypeNameSet>> names, bool cppRanges);
    bool identify(std::size_t index, const ProjectSyntaxUnit& unit, const source::SourceFile& source);
    bool restore(std::size_t index, const ProjectSyntaxUnit& unit, const source::SourceFile& source,
                 std::unique_ptr<ast::AstArena>& arena, ast::AstNode*& tree);
    void publish(std::size_t index, const ProjectSyntaxUnit& unit) const;
    void finish(const std::function<void(std::string_view)>& report) const;

private:
    struct Entry final
    {
        std::string id;
        std::string text;
        std::string key;
        bool restored = false;
    };

    TemplateParseCache cache_;
    std::string membershipKey_;
    std::vector<std::string> contexts_;
    std::vector<Entry> entries_;
};
} // namespace nativesharp::frontend::internal
