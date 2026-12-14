#include <backend/targets/riscv64/rv64_instr_adapter.h>
#include <backend/targets/riscv64/rv64_defs.h>
#include <algorithm>

namespace BE::Targeting::RV64
{
    using namespace BE::RV64;

    namespace
    {
        Instr* target(MInstruction* inst)
        {
            return inst->kind == InstKind::TARGET ? static_cast<Instr*>(inst) : nullptr;
        }

        bool zero(Register r) { return !r.isVreg && r.rId == 0; }

        // The implicit ABI arguments of CALL are fixed and never rewritten.
        // RET records its return-value use in rs2 (x0 for void).
        template <class F>
        void readOperands(MInstruction* inst, F visit)
        {
            if (inst->kind == InstKind::SSLOT) return visit(static_cast<FIStoreInst*>(inst)->src);
            auto* i = target(inst);
            if (!i) return;
            switch (opType(i->op))
            {
                case OpType::R4: visit(i->rs3); [[fallthrough]];
                case OpType::R:
                case OpType::S:
                case OpType::B: visit(i->rs2); [[fallthrough]];
                case OpType::I:
                case OpType::R2:
                    visit(i->rs1);
                    if (i->op == Operator::RET && !zero(i->rs2)) visit(i->rs2);
                    break;
                default: break;
            }
        }

        template <class F>
        void writeOperands(MInstruction* inst, F visit)
        {
            if (inst->kind == InstKind::LSLOT) return visit(static_cast<FILoadInst*>(inst)->dest);
            if (auto* i = target(inst); i && !zero(i->rd)) visit(i->rd);
        }
    }  // namespace

    bool InstrAdapter::isCopy(MInstruction* inst) const
    {
        auto* i = target(inst);
        return i && i->isCopy();
    }

    bool InstrAdapter::isCall(MInstruction* inst) const
    {
        auto* i = target(inst);
        return i && i->op == Operator::CALL;
    }

    bool InstrAdapter::isReturn(MInstruction* inst) const
    {
        auto* i = target(inst);
        if (!i) return false;
        return i->op == Operator::RET || (i->op == Operator::JALR && zero(i->rd) && i->rs1 == PR::ra && i->imme == 0);
    }

    bool InstrAdapter::isUncondBranch(MInstruction* inst) const
    {
        auto* i = target(inst);
        return i && i->op == Operator::JAL && zero(i->rd);
    }

    bool InstrAdapter::isCondBranch(MInstruction* inst) const
    {
        auto* i = target(inst);
        return i && opType(i->op) == OpType::B;
    }

    int InstrAdapter::extractBranchTarget(MInstruction* inst) const
    {
        if (!isCondBranch(inst) && !isUncondBranch(inst)) return -1;
        auto* i = target(inst);
        return i->use_label ? i->label.jmp_label : static_cast<int>(i->imme);
    }

    void InstrAdapter::enumUses(MInstruction* inst, std::vector<Register>& out) const
    {
        readOperands(inst, [&](Register r) { out.push_back(r); });
        if (!isCall(inst)) return;
        auto* call = target(inst);
        for (int n = 0; n < call->call_ireg_cnt; ++n) out.emplace_back(10 + n, I64);
        for (int n = 0; n < call->call_freg_cnt; ++n) out.emplace_back(42 + n, F64);
    }

    void InstrAdapter::enumDefs(MInstruction* inst, std::vector<Register>& out) const
    {
        writeOperands(inst, [&](Register r) { out.push_back(r); });
        if (isCall(inst)) out.push_back(PR::ra);
    }

    void InstrAdapter::replaceUse(MInstruction* inst, const Register& from, const Register& to) const
    {
        readOperands(inst, [&](Register& r) {
            if (r == from) r = to;
        });
    }

    void InstrAdapter::replaceDef(MInstruction* inst, const Register& from, const Register& to) const
    {
        writeOperands(inst, [&](Register& r) {
            if (r == from) r = to;
        });
    }

    void InstrAdapter::enumPhysRegs(MInstruction* inst, std::vector<Register>& out) const
    {
        size_t start = out.size();
        enumUses(inst, out);
        enumDefs(inst, out);
        out.erase(std::remove_if(out.begin() + start, out.end(), [](Register r) { return r.isVreg; }), out.end());
    }

    void InstrAdapter::insertReloadBefore(
        Block* block, std::deque<MInstruction*>::iterator it, const Register& physReg, int frameIndex) const
    {
        block->insts.insert(it, new FILoadInst(physReg, frameIndex));
    }

    void InstrAdapter::insertSpillAfter(
        Block* block, std::deque<MInstruction*>::iterator it, const Register& physReg, int frameIndex) const
    {
        block->insts.insert(std::next(it), new FIStoreInst(physReg, frameIndex));
    }
}  // namespace BE::Targeting::RV64
