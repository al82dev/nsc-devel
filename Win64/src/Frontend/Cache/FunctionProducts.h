#pragma once

#include "nativesharp/Frontend/ProjectOopHirNode.h"
#include "nativesharp/Frontend/TemplateParseCache.h"

#include <functional>
#include <unordered_map>

namespace nativesharp::frontend
{
class ProjectCompilation;
class ProjectMethodBodyModel;
class ProjectOopHirModel;

namespace internal
{
// Only the coordinator owns the generation. The limited dynamic binding
// exposes its slots to the existing filtered HIR workers without changing
// the public model ABI. Each member has one writer, even with nested builds.
class FunctionProducts final
{
public:
    struct Slot final
    {
        std::string key;
        std::string hir;
        std::string mir;
        std::string mirKey;
        std::vector<const ast::AstNode*> nodes;
        std::vector<std::size_t> callees;
        std::vector<std::size_t> scopes;
        std::size_t parameters = 0;
        bool reused = false;
        bool mirReused = false;
    };

    class Binding final
    {
    public:
        explicit Binding(FunctionProducts* current) : saved_(active_)
        {
            active_ = current;
        }

        Binding(const Binding&) = delete;
        Binding& operator=(const Binding&) = delete;

        ~Binding()
        {
            active_ = saved_;
        }

    private:
        FunctionProducts* saved_;
    };

    explicit FunctionProducts(const ProjectCompilation& compilation) : compilation_(compilation)
    {
    }

    void initialize(const std::filesystem::path& root);

    static FunctionProducts* pending(const ProjectCompilation& compilation)
    {
        return active_ && &active_->compilation_ == &compilation && !active_->owner_ ? active_ : nullptr;
    }

    static FunctionProducts* forMir(const ProjectOopHirModel* model);

    Slot* find(std::size_t member)
    {
        return member < slots_.size() && !slots_[member].hir.empty() ? &slots_[member] : nullptr;
    }

    static FunctionProducts* current(const ProjectMethodBodyModel* model)
    {
        return active_ && active_->owner_ == model ? active_ : nullptr;
    }

    std::unique_ptr<ProjectOopHirNode> restore(std::size_t member);
    void capture(std::size_t member, const ProjectOopHirNode& node);
    void publish(const std::function<void(std::string_view)>& report);

private:
    static thread_local FunctionProducts* active_;
    const ProjectCompilation& compilation_;
    const ProjectMethodBodyModel* owner_ = nullptr;
    TemplateParseCache cache_;
    std::string key_;
    std::string previous_;
    std::vector<Slot> slots_;
};
} // namespace internal
} // namespace nativesharp::frontend
