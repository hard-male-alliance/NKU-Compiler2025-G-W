#include <backend/targets/riscv64/passes/lowering/frame_lowering.h>
#include <backend/isel/incoming_arguments.h>
#include <backend/targets/riscv64/rv64_instr_adapter.h>
#include <debug.h>

namespace BE::RV64::Passes::Lowering
{
    void FrameAddress::resolve(Instr& inst, std::deque<MInstruction*>& out)
    {
        Register& src = opType(inst.op) == OpType::S ? inst.rs2 : inst.rs1;
        src           = base;
        if (fitsI12(inst.imme)) return;

        int64_t low = inst.imme & 4095;
        if (low >= 2048) low -= 4096;
        const int64_t high = inst.imme - low;
        if (high != bias)
        {
            Register tmp = scratch.dt ? scratch : getVReg(I64);
            page         = scratch.dt ? scratch : getVReg(I64);
            out.push_back(createUInst(Operator::LI, tmp, high));
            out.push_back(createRInst(Operator::ADD, page, base, tmp));
            bias = high;
        }
        src       = page;
        inst.imme = low;
    }

    namespace
    {
        using Sequence = std::deque<MInstruction*>;

        void lowerLocal(Instr& inst, const MFrameInfo& frame, FrameAddress& address, Sequence& out)
        {
            ASSERT(inst.fiop->ot == Operand::Type::FRAME_INDEX);
            int64_t offset = frame.getObjectOffset(static_cast<FrameIndexOperand*>(inst.fiop)->frameIndex);
            ASSERT(offset >= 0);
            delete inst.fiop;
            inst.fiop    = nullptr;
            inst.use_ops = false;
            inst.imme += offset;
            address.resolve(inst, out);
        }
    }  // namespace

    void FrameLoweringPass::runOnModule(BE::Module& module)
    {
        for (auto* func : module.functions) runOnFunction(func);
    }

    void FrameLoweringPass::runOnFunction(BE::Function* func)
    {
        func->frameInfo.calculateOffsets();
        for (auto& [_, block] : func->blocks)
        {
            Sequence     out;
            FrameAddress address(*func);
            for (auto* mi : block->insts)
            {
                ASSERT(mi->kind == InstKind::TARGET);
                auto& inst = *static_cast<Instr*>(mi);
                if (inst.fiop) lowerLocal(inst, func->frameInfo, address, out);
                if (inst.op == Operator::CALL) address.invalidate();
                out.push_back(mi);
            }
            block->insts.swap(out);
        }

        auto load = [func](Register dst, int offset) {
            auto* inst        = createIInst(loadOp(dst.dt), dst, func->hasDynamicStack ? PR::fp : PR::sp, offset);
            inst->incomingArg = true;
            return inst;
        };
        lowerIncoming(*func, ABI::LP64D, Targeting::RV64::InstrAdapter{}, moveReg, load);
    }
}  // namespace BE::RV64::Passes::Lowering
