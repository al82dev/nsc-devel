#include "nativesharp/Passes/CopyPropagationPass.h"

#include "nativesharp/MIR/MirBlock.h"
#include "nativesharp/MIR/MirFunction.h"
#include "nativesharp/MIR/MirInstruction.h"
#include "nativesharp/MIR/MirModule.h"
#include "nativesharp/MIR/MirOpcode.h"
#include "nativesharp/MIR/MirValue.h"
#include "nativesharp/Passes/PassContext.h"

#include <unordered_map>
#include <vector>

namespace nativesharp::passes
{
std::string_view CopyPropagationPass::name() const noexcept
{
    return "copy-propagation";
}

PassRequirements CopyPropagationPass::requirements() const noexcept
{
    return PassRequirements::none();
}

PreservedAnalyses CopyPropagationPass::preservedAnalyses() const noexcept
{
    return PreservedAnalyses::cfgAndDominance();
}

PassRunResult CopyPropagationPass::run(PassContext& context, std::string& error)
{
    (void)error;
    PassRunResult result;
    mir::MirModule* module = context.module();
    if (module == nullptr)
    {
        return result;
    }

    std::unordered_map<const mir::MirValue*, mir::MirValue*> replacements;
    for (mir::MirFunction* function : module->functions())
    {
        if (function == nullptr || !function->defined())
        {
            continue;
        }
        for (mir::MirBlock* block : function->blocks())
        {
            for (mir::MirInstruction* instruction : block->instructions())
            {
                if (instruction != nullptr && instruction->opcode() == mir::MirOpcode::Copy &&
                    instruction->result() != nullptr && instruction->operands().size() == 1 &&
                    instruction->operands()[0] != instruction->result())
                {
                    replacements.emplace(instruction->result(), instruction->operands()[0]);
                }
            }
        }
    }

    if (replacements.empty())
    {
        return result;
    }

    // Compress each path to its final value. A null edge marks a path in
    // progress or an unresolved chain. Keep cyclic copies and their users intact.
    std::vector<mir::MirValue**> path;
    for (auto& pair : replacements)
    {
        path.clear();
        auto* current = pair.second;
        path.push_back(&pair.second);
        pair.second = nullptr;
        while (current)
        {
            const auto found = replacements.find(current);
            if (found == replacements.end())
            {
                break;
            }
            path.push_back(&found->second);
            current = found->second;
            found->second = nullptr;
        }
        for (auto* edge : path)
        {
            *edge = current;
        }
    }
    const auto rewrite = [&](mir::MirValue* value)
    {
        const auto found = replacements.find(value);
        return found == replacements.end() || !found->second ? value : found->second;
    };

    for (mir::MirFunction* function : module->functions())
    {
        if (function == nullptr || !function->defined())
        {
            continue;
        }
        for (mir::MirBlock* block : function->blocks())
        {
            std::vector<mir::MirInstruction*> retained;
            retained.reserve(block->instructions().size());
            for (mir::MirInstruction* instruction : block->instructions())
            {
                if (instruction != nullptr && instruction->opcode() == mir::MirOpcode::Copy &&
                    instruction->result() != nullptr && rewrite(instruction->result()) != instruction->result())
                {
                    result.changed = true;
                    ++result.transformations;
                    continue;
                }
                if (instruction)
                {
                    instruction->rewriteValueUses(rewrite);
                }
                retained.push_back(instruction);
            }
            block->replaceInstructions(std::move(retained));
        }
    }

    return result;
}
} // namespace nativesharp::passes
