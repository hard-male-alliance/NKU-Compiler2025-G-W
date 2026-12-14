#include <backend/targets/riscv64/passes/lowering/stack_lowering.h>
#include <backend/targets/riscv64/passes/lowering/frame_lowering.h>
#include <backend/targets/riscv64/rv64_instr_adapter.h>
#include <backend/targets/riscv64/rv64_reg_info.h>
#include <bitset>
#include <vector>

namespace BE::RV64::Passes::Lowering
{
    namespace
    {
        using Sequence = std::deque<MInstruction*>;
        const Targeting::RV64::InstrAdapter adapter;

        std::vector<Register> savedRegisters(const Function& func)
        {
            std::bitset<64>       written;
            std::vector<Register> defs;
            if (func.hasDynamicStack) written.set(PR::fp.rId);
            for (auto& [_, block] : func.blocks)
            {
                for (auto* mi : block->insts)
                {
                    defs.clear();
                    adapter.enumDefs(mi, defs);
                    for (auto reg : defs) written.set(reg.rId);
                }
            }

            Targeting::RV64::RegInfo info;
            std::vector<Register>    saved;
            if (written.test(PR::ra.rId)) saved.push_back(PR::ra);
            for (int id : info.calleeSavedIntRegs())
                if (written.test(id)) saved.push_back(PR::getPR(id));
            for (int id : info.calleeSavedFloatRegs())
                if (written.test(id)) saved.push_back(PR::getPR(id));
            return saved;
        }

        void adjust(Sequence& out, int64_t bytes, Register base = PR::sp)
        {
            if (!bytes && base == PR::sp) return;
            if (fitsI12(bytes))
            {
                out.push_back(createIInst(Operator::ADDI, PR::sp, base, static_cast<int>(bytes)));
                return;
            }
            out.push_back(createUInst(Operator::LI, PR::t6, bytes));
            out.push_back(createRInst(Operator::ADD, PR::sp, base, PR::t6));
        }

        struct Layout
        {
            std::vector<Register> saved;
            int                   top;
            int64_t               rest;
            bool                  dynamic;

            explicit Layout(Function& func) : saved(savedRegisters(func)), dynamic(func.hasDynamicStack)
            {
                // In a large frame push the save area first. This keeps every
                // save within imm12 without writing below the current SP.
                int saveSize   = (static_cast<int>(saved.size()) * 8 + 15) & -16;
                func.stackSize = func.frameInfo.calculateOffsets() + saveSize;
                top            = fitsI12(func.stackSize) ? static_cast<int>(func.stackSize) : saveSize;
                rest           = func.stackSize - top;
            }

            void enter(Sequence& out) const
            {
                adjust(out, -top);
                int offset = top;
                for (auto reg : saved) out.push_back(createSInst(storeOp(reg.dt), reg, PR::sp, offset -= 8));
                adjust(out, -rest);
                if (dynamic) out.push_back(moveReg(PR::fp, PR::sp));
            }

            void leave(Sequence& out) const
            {
                adjust(out, rest, dynamic ? PR::fp : PR::sp);
                int offset = top;
                for (auto reg : saved) out.push_back(createIInst(loadOp(reg.dt), reg, PR::sp, offset -= 8));
                adjust(out, top);
            }
        };

        Instr* lowerSlot(MInstruction* mi, const MFrameInfo& frame)
        {
            if (mi->kind == InstKind::LSLOT)
            {
                auto* load = static_cast<FILoadInst*>(mi);
                auto  dst  = load->dest;
                auto* inst = createIInst(loadOp(dst.dt), dst, PR::sp, 0);
                inst->imme = frame.getSpillSlotOffset(load->frameIndex);
                return inst;
            }
            ASSERT(mi->kind == InstKind::SSLOT);
            auto* store = static_cast<FIStoreInst*>(mi);
            auto  src   = store->src;
            auto* inst  = createSInst(storeOp(src.dt), src, PR::sp, 0);
            inst->imme  = frame.getSpillSlotOffset(store->frameIndex);
            return inst;
        }

        Instr* lowerInstruction(MInstruction* mi, const Function& func, FrameAddress& address, Sequence& out)
        {
            if (mi->kind != InstKind::TARGET)
            {
                auto* inst = lowerSlot(mi, func.frameInfo);
                MInstruction::delInst(mi);
                ASSERT(inst->imme >= 0);
                address.resolve(*inst, out);
                return inst;
            }

            auto* inst = static_cast<Instr*>(mi);
            if (inst->isCopy() && inst->rd.rId == inst->rs1.rId)
            {
                delete inst;
                return nullptr;
            }
            if (inst->incomingArg)
            {
                inst->imme += func.stackSize;
                inst->incomingArg = false;
                address.resolve(*inst, out);
            }
            if (inst->op == Operator::CALL || inst->rd.rId == PR::t6.rId) address.invalidate();
            return inst;
        }
    }  // namespace

    void StackLoweringPass::runOnModule(BE::Module& module)
    {
        for (auto* func : module.functions) lowerFunction(func);
    }

    void StackLoweringPass::lowerFunction(BE::Function* func)
    {
        Layout frame(*func);
        for (auto& [id, block] : func->blocks)
        {
            Sequence     out;
            FrameAddress address(*func, PR::t6);
            if (id == func->blocks.begin()->first) frame.enter(out);
            for (auto* mi : block->insts)
            {
                auto* inst = lowerInstruction(mi, *func, address, out);
                if (!inst) continue;
                if (adapter.isReturn(inst)) frame.leave(out);
                out.push_back(inst);
            }
            block->insts.swap(out);
        }
    }
}  // namespace BE::RV64::Passes::Lowering
