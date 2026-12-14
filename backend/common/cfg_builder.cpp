#include <backend/common/cfg_builder.h>

namespace BE::MIR
{
    CFG* CFGBuilder::buildCFGForFunction(BE::Function* func)
    {
        if (!func || func->blocks.empty()) return nullptr;
        auto* cfg = new CFG;
        for (auto& [id, block] : func->blocks) cfg->addNewBlock(id, block);
        cfg->entry_block = func->blocks.begin()->second;

        // Emission follows map order. Empty blocks fall through as well,
        // and a removed block can leave a gap between consecutive labels.
        Block* prev = nullptr;
        for (auto& [id, block] : func->blocks)
        {
            if (prev) cfg->makeEdge(prev->blockId, id);
            prev = fallsThrough(*cfg, *block) ? block : nullptr;
        }
        return cfg;
    }

    bool CFGBuilder::fallsThrough(CFG& cfg, Block& block) const
    {
        for (auto* inst : block.insts)
        {
            if (adapter_->isReturn(inst))
            {
                if (!cfg.ret_block) cfg.ret_block = &block;
                return false;
            }
            bool jump = adapter_->isUncondBranch(inst);
            if (!jump && !adapter_->isCondBranch(inst)) continue;
            int target = adapter_->extractBranchTarget(inst);
            if (target >= 0 && cfg.blocks.count(target)) cfg.makeEdge(block.blockId, target);
            if (jump) return false;
        }
        return true;
    }
}  // namespace BE::MIR
