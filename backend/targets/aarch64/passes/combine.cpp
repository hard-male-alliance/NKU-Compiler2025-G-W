#include <backend/targets/aarch64/passes/combine.h>
#include <backend/targets/aarch64/aarch64_defs.h>
#include <backend/targets/aarch64/aarch64_instr_adapter.h>
#include <unordered_map>

namespace BE::AArch64
{
    namespace
    {
        using Uses = std::unordered_map<uint32_t, unsigned>;

        Uses countUses(const Function& func)
        {
            Targeting::AArch64::InstrAdapter adapter;
            std::vector<Register>            regs;
            Uses                             uses;
            for (auto& [id, block] : func.blocks)
                for (auto* inst : block->insts)
                {
                    regs.clear();
                    adapter.enumUses(inst, regs);
                    for (auto reg : regs)
                        if (reg.isVreg) ++uses[reg.rId];
                }
            return uses;
        }

        Register reg(const Instr& inst, size_t i) { return static_cast<RegOperand*>(inst.operands[i])->reg; }

        Instr* multiplyAdd(Instr& mul, Instr& add, Register tmp)
        {
            if ((add.op != Operator::ADD && add.op != Operator::SUB) || add.operands.size() != 3) return nullptr;
            if (!dynamic_cast<RegOperand*>(add.operands[2])) return nullptr;
            const auto lhs = reg(add, 1), rhs = reg(add, 2);
            if (!(tmp == rhs) && !(add.op == Operator::ADD && tmp == lhs)) return nullptr;
            const auto op = add.op == Operator::ADD ? Operator::MADD : Operator::MSUB;
            return new Instr(op, {r(reg(add, 0)), r(reg(mul, 1)), r(reg(mul, 2)), r(tmp == lhs ? rhs : lhs)});
        }

        Instr* foldAddress(Instr& addr, Instr& access, Register tmp)
        {
            if ((access.op != Operator::LDR && access.op != Operator::STR) || access.operands.size() != 2)
                return nullptr;
            const auto& mem  = *static_cast<MemOperand*>(access.operands[1]);
            const auto  data = reg(access, 0);
            if (addr.op == Operator::MOVZ && static_cast<ImmeOperand*>(addr.operands[1])->value == 0 &&
                access.op == Operator::STR && tmp == data)
                return new Instr(
                    access.op, {r(data.dt == I32 ? PR::wzr : PR::xzr), new MemOperand(mem.base, mem.offset)});
            if (!(tmp == mem.base) || mem.offset) return nullptr;

            if (addr.op == Operator::LA)
            {
                const auto& symbol = static_cast<SymbolOperand*>(addr.operands[1])->name;
                addr.op            = Operator::ADRP;
                return new Instr(access.op, {r(data), r(tmp), new SymbolOperand(symbol)});
            }
            if (addr.op != Operator::ADD || addr.operands.size() != 4) return nullptr;
            const auto shift = static_cast<ImmeOperand*>(addr.operands[3])->value;
            if (shift && shift != (data.dt->getDataWidth() == 4 ? 2 : 3)) return nullptr;
            return new Instr(access.op, {r(data), r(reg(addr, 1)), r(reg(addr, 2)), imm(shift)});
        }

        // Match before allocation, while virtual IDs still distinguish values
        // and their W/X views. Adjacency keeps all inputs available unchanged.
        Instr* fuse(Instr& def, Instr& use, const Uses& uses)
        {
            if (def.op != Operator::MUL && def.op != Operator::LA && def.op != Operator::ADD &&
                def.op != Operator::MOVZ)
                return nullptr;
            const auto tmp = reg(def, 0);
            if (!tmp.isVreg) return nullptr;
            auto it = uses.find(tmp.rId);
            if (it == uses.end() || it->second != 1) return nullptr;
            if (def.op == Operator::MUL) return multiplyAdd(def, use, tmp);
            return foldAddress(def, use, tmp);
        }

        void combineBlock(Block& block, const Uses& uses)
        {
            auto&  seq = block.insts;
            size_t end = 0;
            for (auto* inst : seq)
            {
                auto* prev        = end ? static_cast<Instr*>(seq[end - 1]) : nullptr;
                auto* replacement = prev ? fuse(*prev, *static_cast<Instr*>(inst), uses) : nullptr;
                if (replacement)
                {
                    if (prev->op != Operator::ADRP) MInstruction::delInst(seq[--end]);
                    MInstruction::delInst(inst);
                    inst = replacement;
                }
                seq[end++] = inst;
            }
            seq.resize(end);
        }
    }  // namespace

    void combine(Module& module)
    {
        for (auto* func : module.functions)
        {
            auto uses = countUses(*func);
            for (auto& [id, block] : func->blocks) combineBlock(*block, uses);
        }
    }
}  // namespace BE::AArch64
