#include "SourceSyntaxCache.h"

#include "CachePayloadWriter.h"
#include "../Generics/Cache/TemplateCatalogCodec.h"
#include "nativesharp/Basic/Sha256.h"
#include "nativesharp/Basic/Version.h"

#include <algorithm>
#include <unordered_map>

namespace nativesharp::frontend::internal
{
namespace
{
std::string digest(std::string_view bytes)
{
    return basic::sha256Hex(basic::sha256({reinterpret_cast<const std::uint8_t*>(bytes.data()), bytes.size()}));
}

void pathField(std::string& out, const std::filesystem::path& path)
{
    const auto utf8 = path.lexically_normal().generic_u8string();
    CachePayloadWriter::string(out, {reinterpret_cast<const char*>(utf8.data()), utf8.size()});
}

} // namespace

void SourceSyntaxCache::initialize(const std::filesystem::path& root, std::size_t unitCount,
                                   const compilation::ProjectGraph& graph,
                                   const compilation::ProjectLoadOptions& options,
                                   std::span<const std::shared_ptr<const parser::KnownTypeNameSet>> names,
                                   bool cppRanges)
{
    if (root.empty() || unitCount == 0)
    {
        return;
    }
    cache_.setRoot(root / "source-units");
    entries_.resize(unitCount);
    std::string owner = "nsc-source-membership-v1";
    pathField(owner, graph.rootProjectFile());
    membershipKey_ = digest(owner);

    std::string settings = "nsc-source-syntax-v2";
    CachePayloadWriter::string(settings, kCompilerBuildId);
    CachePayloadWriter::byte(settings, cppRanges);
    CachePayloadWriter::byte(settings, options.usePrecompiledSnapshots);
    CachePayloadWriter::string(settings, options.standardPackageOptimization);
    for (const auto& path :
         {options.libraryReferenceRoot, options.libraryReferenceFallbackRoot, options.standardPackageRoot})
    {
        CachePayloadWriter::byte(settings, path.has_value());
        if (path)
        {
            pathField(settings, *path);
        }
    }
    for (const auto& limit : {options.genericInstantiationDepth, options.genericInstantiationCount})
    {
        CachePayloadWriter::byte(settings, limit.has_value());
        if (limit)
        {
            CachePayloadWriter::u64(settings, *limit);
        }
    }
    // Grammar depends on the visible type set, not its hash iteration order.
    // Projects commonly share the same index. Hash each distinct index once.
    std::unordered_map<const parser::KnownTypeNameSet*, std::string> indexes;
    for (const auto& project : graph.projects())
    {
        const auto* index = names[contexts_.size()].get();
        auto [it, inserted] = indexes.try_emplace(index);
        if (inserted)
        {
            std::vector<std::string_view> sorted(index->begin(), index->end());
            std::sort(sorted.begin(), sorted.end());
            std::string material;
            for (const auto name : sorted)
            {
                CachePayloadWriter::string(material, name);
            }
            it->second = digest(material);
        }
        std::string context = settings + it->second;
        CachePayloadWriter::string(context, project.moduleName());
        CachePayloadWriter::byte(context, static_cast<std::uint8_t>(project.panicProfile()));
        CachePayloadWriter::u64(context, project.projectReferences().size());
        for (const auto& path : project.projectReferences())
        {
            pathField(context, path);
        }
        for (const auto& library : project.libraryReferences())
        {
            pathField(context, library.libraryPath);
            pathField(context, library.metadataPath);
        }
        contexts_.push_back(digest(context));
    }
}

bool SourceSyntaxCache::identify(std::size_t index, const ProjectSyntaxUnit& unit, const source::SourceFile& source)
{
    if (!cache_.enabled() || unit.isPrecompiled() || unit.origin() != SyntaxUnitOrigin::Source)
    {
        return false;
    }
    auto& entry = entries_[index];
    std::string location;
    CachePayloadWriter::string(location, unit.moduleName());
    pathField(location, source.path());
    entry.id = digest(location);
    // Use the actual post-comptime bytes. Neither file time nor ordinal is a validity proof.
    entry.text = digest(source.buffer());
    entry.key = digest(contexts_.at(unit.projectOrdinal()) + entry.id + entry.text);
    return unit.tokens().size() >= minimumTokens;
}

bool SourceSyntaxCache::restore(std::size_t index, const ProjectSyntaxUnit& unit, const source::SourceFile& source,
                                std::unique_ptr<ast::AstArena>& arena, ast::AstNode*& tree)
{
    auto& entry = entries_[index];
    std::string payload, error;
    bool hit = false;
    if (!cache_.restore(entry.key, payload, hit, error) || !hit)
    {
        return false;
    }
    // Lexemes and values are supplied by this build's lexer over identical
    // source bytes. Validate the selected stream, including conditional gaps.
    CachePayloadReader reader(payload);
    const auto matches = [&]
    {
        std::uint64_t count = 0;
        if (!reader.u64(count) || count != unit.tokens().size())
        {
            return false;
        }
        for (const auto& token : unit.tokens())
        {
            std::uint32_t kind = 0, begin = 0, end = 0;
            if (!reader.u32(kind) || !reader.u32(begin) || !reader.u32(end) ||
                kind != static_cast<std::uint32_t>(token.kind()) || begin != token.range().begin().offset() ||
                end != token.range().end().offset() || token.range().begin().fileId() != source.id() ||
                token.range().end().fileId() != source.id() || end < begin || end > source.buffer().size() ||
                token.lexeme() != source.buffer().substr(begin, end - begin))
            {
                return false;
            }
        }
        return true;
    };
    if (!matches())
    {
        return false;
    }
    arena = std::make_unique<ast::AstArena>();
    tree = deserializeAstNodeTree(*arena, reader, source.id());
    if (!tree || !reader.remaining().empty())
    {
        cache_.quarantine(entry.key);
        return false;
    }
    entry.restored = true;
    return true;
}

void SourceSyntaxCache::publish(std::size_t index, const ProjectSyntaxUnit& unit) const
{
    // The parser's pristine result precedes macro lowering and generic rewriting.
    std::string error;
    std::string payload;
    payload.reserve(8 + unit.tokens().size() * 12);
    CachePayloadWriter::u64(payload, unit.tokens().size());
    for (const auto& token : unit.tokens())
    {
        CachePayloadWriter::u32(payload, static_cast<std::uint32_t>(token.kind()));
        CachePayloadWriter::u32(payload, token.range().begin().offset());
        CachePayloadWriter::u32(payload, token.range().end().offset());
    }
    payload += serializeAstNodeTree(unit.syntaxTree());
    (void)cache_.store(entries_[index].key, payload, error);
}

void SourceSyntaxCache::finish(const std::function<void(std::string_view)>& report) const
{
    if (!cache_.enabled())
    {
        return;
    }
    // A snapshot contains only the active sources. Old content-addressed
    // payloads can remain on disk without retaining a removed project member.
    constexpr std::size_t width = 64;
    std::string before, current, error;
    bool hit = false;
    std::unordered_map<std::string_view, std::string_view> previous;
    if (cache_.restore(membershipKey_, before, hit, error) && hit && before.size() % (3 * width) == 0)
    {
        for (std::string_view rest(before); !rest.empty(); rest.remove_prefix(3 * width))
        {
            previous.emplace(rest.substr(0, width), rest.substr(width, 2 * width));
        }
    }
    std::size_t added = 0, edited = 0, context = 0, reused = 0, total = 0;
    for (const auto& entry : entries_)
    {
        if (entry.id.empty())
        {
            continue;
        }
        current.append(entry.id).append(entry.text).append(entry.key);
        ++total;
        if (entry.restored)
        {
            ++reused;
        }
        const auto found = previous.find(entry.id);
        if (found == previous.end())
        {
            ++added;
        }
        else
        {
            if (found->second.substr(0, width) != entry.text)
            {
                ++edited;
            }
            else if (found->second.substr(width) != entry.key)
            {
                ++context;
            }
            previous.erase(found);
        }
    }
    if (before != current)
    {
        (void)cache_.store(membershipKey_, current, error);
    }
    if (report)
    {
        report("source-syntax-cache: units=" + std::to_string(total) + " parsed=" + std::to_string(total - reused) +
               " restored=" + std::to_string(reused) + " added=" + std::to_string(added) +
               " removed=" + std::to_string(previous.size()) + " edited=" + std::to_string(edited) +
               " context-changed=" + std::to_string(context));
    }
}
} // namespace nativesharp::frontend::internal
