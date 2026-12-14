#include <middleend/pass/unify_return.h>
#include <middleend/module/ir_module.h>
#include <middleend/pass/analysis/analysis_manager.h>

namespace ME
{
    void UnifyReturnPass::runOnModule(Module& module)
    {
        for (auto* f : module.functions) runOnFunction(*f);
    }

    void UnifyReturnPass::runOnFunction(Function& f)
    {
        std::vector<Block*> exits;
        for (auto& [id, block] : f.blocks)
            if (!block->insts.empty() && block->insts.back()->opcode == Operator::RET) exits.push_back(block);
        if (exits.size() < 2) return;

        auto* join  = f.createBlock();
        auto* label = getLabelOperand(join->blockId);
        auto  type  = f.funcDef->retType;
        auto* phi   = type == DataType::VOID ? nullptr : new PhiInst(type, getRegOperand(f.getNewRegId()));
        for (auto* block : exits)
        {
            auto* ret = static_cast<RetInst*>(block->insts.back());
            if (phi) phi->addIncoming(ret->res, getLabelOperand(block->blockId));
            block->insts.back() = new BrUncondInst(label);
            delete ret;
        }
        if (phi) join->insertBack(phi);
        join->insertBack(new RetInst(type, phi ? phi->res : nullptr));
        Analysis::AM.invalidate(f);
    }
}  // namespace ME
