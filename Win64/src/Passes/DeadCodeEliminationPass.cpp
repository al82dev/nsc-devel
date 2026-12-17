#include "nativesharp/Passes/DeadCodeEliminationPass.h"

#include "nativesharp/MIR/MirBlock.h"
#include "nativesharp/MIR/MirFunction.h"
#include "nativesharp/MIR/MirInstruction.h"
#include "nativesharp/MIR/MirModule.h"
#include "nativesharp/MIR/MirValue.h"
#include "nativesharp/Passes/MirEffectClassifier.h"
#include "nativesharp/Passes/PassContext.h"

#include <cstddef>
#include <unordered_map>
#include <vector>

namespace nativesharp::passes
{
std::string_view DeadCodeEliminationPass::name() const noexcept
{
    return "dead-code-elimination";
}

PassRequirements DeadCodeEliminationPass::requirements() const noexcept
{
    return PassRequirements::none();
}

PreservedAnalyses DeadCodeEliminationPass::preservedAnalyses() const noexcept
{
    return PreservedAnalyses::cfgAndDominance();
}

PassRunResult DeadCodeEliminationPass::run(PassContext& context, std::string& error)
{
    (void)error;
    PassRunResult result;
    mir::MirModule* module = context.module();
    if (module == nullptr)
    {
        return result;
    }

    struct UseInfo
    {
        std::size_t count = 0;
        mir::MirInstruction* definition = nullptr;
        bool removed = false;
    };

    for (mir::MirFunction* function : module->functions())
    {
        if (function == nullptr || !function->defined())
        {
            continue;
        }

        std::unordered_map<const mir::MirValue*, UseInfo> uses;
        for (const auto* block : function->blocks())
        {
            for (auto* instruction : block->instructions())
            {
                if (instruction->result())
                {
                    uses[instruction->result()].definition = instruction;
                }
                for (const auto* operand : instruction->operands())
                {
                    ++uses[operand].count;
                }
                for (const auto& incoming : instruction->phiIncoming())
                {
                    ++uses[incoming.value].count;
                }
            }
        }

        std::vector<mir::MirInstruction*> pending;
        const auto enqueue = [&](UseInfo& info)
        {
            if (info.count == 0 && info.definition && MirEffectClassifier::removableWhenUnused(info.definition))
            {
                info.removed = true;
                pending.push_back(info.definition);
            }
        };
        for (auto& entry : uses)
        {
            enqueue(entry.second);
        }
        if (pending.empty())
        {
            continue;
        }

        const auto release = [&](const mir::MirValue* value)
        {
            auto& info = uses.at(value);
            if (--info.count == 0)
            {
                enqueue(info);
            }
        };
        while (!pending.empty())
        {
            const auto* instruction = pending.back();
            pending.pop_back();
            for (const auto* operand : instruction->operands())
            {
                release(operand);
            }
            for (const auto& incoming : instruction->phiIncoming())
            {
                release(incoming.value);
            }
            result.changed = true;
            ++result.transformations;
        }

        for (auto* block : function->blocks())
        {
            std::vector<mir::MirInstruction*> retained;
            retained.reserve(block->instructions().size());
            for (auto* instruction : block->instructions())
            {
                if (!instruction->result() || !uses.at(instruction->result()).removed)
                {
                    retained.push_back(instruction);
                }
            }
            if (retained.size() != block->instructions().size())
            {
                block->replaceInstructions(std::move(retained));
            }
        }
    }

    return result;
}
} // namespace nativesharp::passes
