#pragma once

#include <cstddef>
#include <memory>

namespace nativesharp::frontend
{
class ProjectCompilation;
class ProjectBodyCache;

// One analysis request. Published caches contain detached facts, never AST
// addresses, compilation objects or links to older generations.
struct ProjectBodyReuse final
{
    const ProjectCompilation& compilation;
    std::shared_ptr<const ProjectBodyCache> previous;
    std::shared_ptr<ProjectBodyCache> current;
    std::size_t invalidatedProjects = 0;
};
} // namespace nativesharp::frontend
