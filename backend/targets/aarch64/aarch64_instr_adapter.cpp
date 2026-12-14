#include <backend/targets/aarch64/aarch64_instr_adapter.h>
#include <backend/targets/aarch64/aarch64_defs.h>
#include <iterator>

namespace BE::Targeting::AArch64
{
    using namespace BE::AArch64;

    namespace
    {
        Operator opcode(MInstruction* inst)
        {
            return inst->kind == InstKind::TARGET ? static_cast<Instr*>(inst)->op : Operator::NOP;
        }

        // Target instructions put their destinations before all input operands.
        size_t destinations(Operator op)
        {
            switch (op)
            {
                case Operator::STP:
                case Operator::STR:
                case Operator::CMP:
                case Operator::FCMP:
                case Operator::FCCMP: return 0;
                case Operator::LDP: return 2;
                default: return getOpInfoType(op) == OpType::L ? 0 : 1;
            }
        }

        template <class Visit>
        void explicitRegs(MInstruction* inst, bool defs, Visit visit)
        {
            if (inst->kind == InstKind::LSLOT && defs) return visit(static_cast<FILoadInst*>(inst)->dest);
            if (inst->kind == InstKind::SSLOT && !defs) return visit(static_cast<FIStoreInst*>(inst)->src);
            if (inst->kind != InstKind::TARGET) return;
            auto& target = *static_cast<Instr*>(inst);
            auto& ops    = target.operands;
            // MOVK updates one halfword and preserves all the other bits of its destination.
            const size_t count = destinations(target.op);
            const size_t begin = defs || target.op == Operator::MOVK ? 0 : count;
            const size_t end   = defs ? std::min(count, ops.size()) : ops.size();
            for (size_t i = begin; i < end; ++i)
            {
                if (auto* reg = dynamic_cast<RegOperand*>(ops[i]))
                    visit(reg->reg);
                else if (auto* mem = dynamic_cast<MemOperand*>(ops[i]))
                    visit(mem->base);
            }
        }

        template <class Visit>
        void implicitRegs(MInstruction* inst, bool defs, Visit visit)
        {
            const auto op = opcode(inst);
            if (op != Operator::BL && op != Operator::RET) return;
            auto& target = *static_cast<Instr*>(inst);
            if (defs == (op == Operator::BL))
            {
                visit(PR::x30);
                if (target.result) visit(Register(0, target.result));
            }
            if (defs || op != Operator::BL) return;
            for (int i = 0; i < target.gprs; ++i) visit(Register(i, I64));
            for (int i = 0; i < target.fprs; ++i) visit(Register(i, F32));
        }
    }  // namespace

    bool InstrAdapter::isCopy(MInstruction* inst) const
    {
        auto op = opcode(inst);
        if (op != Operator::MOV && op != Operator::FMOV) return false;
        const auto& ops = static_cast<Instr*>(inst)->operands;
        return ops[0]->dt == ops[1]->dt && dynamic_cast<RegOperand*>(ops[1]);
    }

    bool InstrAdapter::isCall(MInstruction* inst) const { return opcode(inst) == Operator::BL; }
    bool InstrAdapter::isReturn(MInstruction* inst) const { return opcode(inst) == Operator::RET; }
    bool InstrAdapter::isUncondBranch(MInstruction* inst) const { return opcode(inst) == Operator::B; }
    bool InstrAdapter::isCondBranch(MInstruction* inst) const
    {
        const auto op = opcode(inst);
        return op != Operator::B && getOpInfoType(op) == OpType::L;
    }

    int InstrAdapter::extractBranchTarget(MInstruction* inst) const
    {
        if (getOpInfoType(opcode(inst)) != OpType::L) return -1;
        const auto& ops   = static_cast<Instr*>(inst)->operands;
        auto*       label = ops.empty() ? nullptr : dynamic_cast<LabelOperand*>(ops.back());
        return label ? label->targetBlockId : -1;
    }

    void InstrAdapter::enumUses(MInstruction* inst, std::vector<Register>& out) const
    {
        auto add = [&](Register reg) { out.push_back(reg); };
        explicitRegs(inst, false, add);
        implicitRegs(inst, false, add);
    }

    void InstrAdapter::enumDefs(MInstruction* inst, std::vector<Register>& out) const
    {
        auto add = [&](Register reg) { out.push_back(reg); };
        explicitRegs(inst, true, add);
        implicitRegs(inst, true, add);
    }

    void InstrAdapter::replaceUse(MInstruction* inst, const Register& from, const Register& to) const
    {
        explicitRegs(inst, false, [&](Register& reg) {
            if (reg == from) reg = to;
        });
    }

    void InstrAdapter::replaceDef(MInstruction* inst, const Register& from, const Register& to) const
    {
        explicitRegs(inst, true, [&](Register& reg) {
            if (reg == from) reg = to;
        });
    }

    void InstrAdapter::enumPhysRegs(MInstruction* inst, std::vector<Register>& out) const
    {
        auto add = [&](Register reg) {
            if (!reg.isVreg) out.push_back(reg);
        };
        for (bool defs : {false, true})
        {
            explicitRegs(inst, defs, add);
            implicitRegs(inst, defs, add);
        }
    }

    void InstrAdapter::insertReloadBefore(
        Block* block, Sequence::iterator it, const Register& reg, int frameIndex) const
    {
        block->insts.insert(it, new FILoadInst(reg, frameIndex));
    }

    void InstrAdapter::insertSpillAfter(Block* block, Sequence::iterator it, const Register& reg, int frameIndex) const
    {
        block->insts.insert(std::next(it), new FIStoreInst(reg, frameIndex));
    }
}  // namespace BE::Targeting::AArch64
