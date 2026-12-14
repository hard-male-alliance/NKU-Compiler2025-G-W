#include <backend/targets/aarch64/passes/lowering/frame_lowering.h>
#include <backend/targets/aarch64/aarch64_defs.h>
#include <backend/targets/aarch64/aarch64_instr_adapter.h>
#include <backend/isel/incoming_arguments.h>

namespace BE::AArch64::Passes::Lowering
{
    namespace
    {
        Instr* moveParam(Register dst, Register src)
        {
            auto move = dst.dt->dt == DataType::Type::FLOAT ? Operator::FMOV : Operator::MOV;
            return new Instr(move, {r(dst), r(src)});
        }

        Instr* loadParam(Register dst, int offset)
        {
            // The distance from the static frame to the caller's SP depends on RA.
            return new Instr(Operator::INCOMING, {r(dst), imm(offset)});
        }

        bool lowerLocal(Sequence& out, MInstruction* inst, const Function& func)
        {
            if (inst->kind != InstKind::TARGET) return false;
            auto& target = *static_cast<Instr*>(inst);
            auto& ops    = target.operands;
            if (ops.size() != 3 || ops[1]->ot != Operand::Type::FRAME_INDEX) return false;

            auto    data   = static_cast<RegOperand*>(ops[0])->reg;
            int     index  = static_cast<FrameIndexOperand*>(ops[1])->frameIndex;
            int64_t offset = func.frameInfo.getObjectOffset(index);
            if (offset < 0) ERROR("Unknown AArch64 local frame index %d", index);
            offset += static_cast<ImmeOperand*>(ops[2])->value;
            auto base = func.hasDynamicStack ? PR::x29 : PR::sp;
            // Keep the full displacement until locals, spills and incoming loads
            // can share a single address window after register allocation.
            if (target.op == Operator::ADD)
                addOffset(out, data, base, offset, PR::x17);
            else
                out.push_back(new Instr(target.op, {r(data), new MemOperand(base, offset)}));
            return true;
        }
    }  // namespace

    void FrameLoweringPass::runOnModule(BE::Module& module)
    {
        for (auto* func : module.functions)
            if (func) lowerFunction(func);
    }

    void FrameLoweringPass::lowerFunction(BE::Function* func)
    {
        func->frameInfo.calculateOffsets();
        for (auto& [id, block] : func->blocks)
        {
            Sequence out;
            for (auto* inst : block->insts)
            {
                if (lowerLocal(out, inst, *func))
                    MInstruction::delInst(inst);
                else
                    out.push_back(inst);
            }
            block->insts.swap(out);
        }
        lowerIncoming(*func, ABI::AAPCS64, Targeting::AArch64::InstrAdapter{}, moveParam, loadParam);
    }
}  // namespace BE::AArch64::Passes::Lowering
