#include <backend/targets/aarch64/passes/lowering/stack_lowering.h>
#include <backend/targets/aarch64/aarch64_defs.h>
#include <backend/targets/aarch64/aarch64_instr_adapter.h>
#include <backend/targets/aarch64/aarch64_reg_info.h>
#include <bitset>

namespace BE::AArch64::Passes::Lowering
{
    namespace
    {
        std::vector<Register> savedRegisters(const Function& func)
        {
            Targeting::AArch64::InstrAdapter     adapter;
            Targeting::AArch64::RegInfo          info;
            std::vector<Register>                defs, saved;
            std::bitset<A64_REGISTER_ID_XZR + 1> gprs, fprs;
            for (auto& [id, block] : func.blocks)
            {
                for (auto* inst : block->insts)
                {
                    defs.clear();
                    adapter.enumDefs(inst, defs);
                    for (auto reg : defs) (reg.dt->dt == DataType::Type::FLOAT ? fprs : gprs).set(reg.rId);
                }
            }

            // BL defines LR implicitly; writes through W or S views still require
            // preserving the full X or D view of each nonvolatile register.
            if (func.hasDynamicStack) saved.push_back(PR::x29);
            if (gprs[info.raRegId()]) saved.push_back(PR::x30);
            for (int id : info.calleeSavedIntRegs())
                if (gprs[id]) saved.emplace_back(id, I64);
            for (int id : info.calleeSavedFloatRegs())
                if (fprs[id]) saved.emplace_back(id, F64);
            return saved;
        }

        struct Frame
        {
            std::vector<Register> saved;
            Register              base;
            int                   top, saveOffset;
            int64_t               rest;

            explicit Frame(Function& func) : saved(savedRegisters(func)), base(func.hasDynamicStack ? PR::x29 : PR::sp)
            {
                int saves      = (static_cast<int>(saved.size()) * 8 + 15) & ~15;
                func.stackSize = func.frameInfo.calculateOffsets() + saves;
                // LDP/STP encode at most +504 for X and D registers. For a large
                // frame, access the save area before allocating the body below it.
                top        = func.stackSize > 512 ? saves : static_cast<int>(func.stackSize);
                saveOffset = top - saves;
                rest       = func.stackSize - top;
            }

            void transfer(Sequence& out, bool restore) const
            {
                for (size_t i = 0; i < saved.size();)
                {
                    int      offset = saveOffset + static_cast<int>(i) * 8;
                    Register a      = saved[i++];
                    if (i == saved.size() || a.dt != saved[i].dt)
                    {
                        memory(out, restore ? Operator::LDR : Operator::STR, a, PR::sp, offset, PR::x16);
                        continue;
                    }
                    auto op = restore ? Operator::LDP : Operator::STP;
                    out.push_back(new Instr(op, {r(a), r(saved[i++]), new MemOperand(PR::sp, offset)}));
                }
            }

            void enter(Sequence& out) const
            {
                addOffset(out, PR::sp, PR::sp, -top, PR::x16);
                transfer(out, false);
                addOffset(out, PR::sp, PR::sp, -rest, PR::x16);
                if (base == PR::x29) out.push_back(new Instr(Operator::MOV, {r(base), r(PR::sp)}));
            }

            void leave(Sequence& out) const
            {
                addOffset(out, PR::sp, base, rest, PR::x16);
                transfer(out, true);
                addOffset(out, PR::sp, PR::sp, top, PR::x16);
            }
        };

        bool redundantMove(const Instr& inst)
        {
            if (inst.op != Operator::MOV && inst.op != Operator::FMOV) return false;
            auto* src = dynamic_cast<RegOperand*>(inst.operands[1]);
            if (!src) return false;
            auto dst = static_cast<RegOperand*>(inst.operands[0])->reg;
            return src->reg.rId == dst.rId && dst.dt->equal(src->reg.dt);
        }

        Instr* lowerInstruction(MInstruction* inst, const Function& func, Register base)
        {
            auto slotAccess = [&](Operator op, Register data, int slot) {
                int64_t offset = func.frameInfo.getSpillSlotOffset(slot);
                if (offset < 0) ERROR("Unknown AArch64 spill slot %d", slot);
                return new Instr(op, {r(data), new MemOperand(base, offset)});
            };
            if (inst->kind == InstKind::LSLOT)
            {
                auto* reload = static_cast<FILoadInst*>(inst);
                return slotAccess(Operator::LDR, reload->dest, reload->frameIndex);
            }
            if (inst->kind == InstKind::SSLOT)
            {
                auto* spill = static_cast<FIStoreInst*>(inst);
                return slotAccess(Operator::STR, spill->src, spill->frameIndex);
            }
            ASSERT(inst->kind == InstKind::TARGET);
            auto* target = static_cast<Instr*>(inst);
            if (redundantMove(*target)) return nullptr;
            if (target->op != Operator::INCOMING) return target;
            auto param  = static_cast<RegOperand*>(target->operands[0])->reg;
            auto offset = static_cast<ImmeOperand*>(target->operands[1])->value;
            return new Instr(Operator::LDR, {r(param), new MemOperand(base, func.stackSize + offset)});
        }

        // A 12-bit scaled displacement covers 16 KiB for W/S and 32 KiB for X/D.
        // Cache one common 16 KiB window in IP0 for accesses beyond direct reach.
        struct FrameWindow
        {
            Register base = PR::sp;
            int64_t  bias = 0;

            void encode(Sequence& out, Instr& inst)
            {
                if (bias && clobbers(inst)) bias = 0;
                if ((inst.op != Operator::LDR && inst.op != Operator::STR) || inst.operands.size() != 2) return;
                auto& mem = *static_cast<MemOperand*>(inst.operands[1]);
                if (!(mem.base == PR::sp || mem.base == PR::x29)) return;
                const int width = inst.operands[0]->dt->getDataWidth();
                if (fitsUnsignedScaledOffset(mem.offset, width) || (mem.offset >= -256 && mem.offset <= 255)) return;
                if (!bias || !(mem.base == base) || !fitsUnsignedScaledOffset(mem.offset - bias, width))
                {
                    constexpr int64_t mask = (A64_IMM12_MASK + 1) * 4 - 1;
                    base                   = mem.base;
                    bias                   = mem.offset % width == 0 ? mem.offset & ~mask : mem.offset;
                    addOffset(out, PR::x16, base, bias, PR::x16);
                }
                mem.base = PR::x16;
                mem.offset -= bias;
            }

            bool clobbers(const Instr& inst) const
            {
                if (inst.op == Operator::BL || getOpInfoType(inst.op) == OpType::L) return true;
                if (inst.operands.empty()) return false;
                auto* dst = dynamic_cast<RegOperand*>(inst.operands.front());
                return dst && dst->reg.dt->dt == DataType::Type::INT &&
                       (dst->reg.rId == base.rId || dst->reg.rId == PR::x16.rId);
            }
        };
    }  // namespace

    void StackLoweringPass::runOnModule(BE::Module& module)
    {
        for (auto* func : module.functions)
            if (func) lowerFunction(func);
    }

    void StackLoweringPass::lowerFunction(BE::Function* func)
    {
        Frame frame(*func);
        for (auto& [id, block] : func->blocks)
        {
            Sequence    out;
            FrameWindow window;
            if (id == func->blocks.begin()->first) frame.enter(out);
            for (auto* inst : block->insts)
            {
                auto* target = lowerInstruction(inst, *func, frame.base);
                if (inst != target) MInstruction::delInst(inst);
                if (!target) continue;
                window.encode(out, *target);
                if (target->op == Operator::RET) frame.leave(out);
                out.push_back(target);
            }
            block->insts.swap(out);
        }
    }
}  // namespace BE::AArch64::Passes::Lowering
