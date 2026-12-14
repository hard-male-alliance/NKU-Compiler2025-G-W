#include <backend/targets/riscv64/rv64_codegen.h>
#include <backend/targets/riscv64/rv64_instr_adapter.h>
#include <limits>

namespace BE::RV64
{
    namespace
    {
        using Op = Operator;

        const char* mnemonic(Op op)
        {
#define X(name, type, _asm, latency) #_asm,
            static constexpr const char* names[] = {RV64_INSTS};
#undef X
            return names[static_cast<unsigned>(op)];
        }

        Op inverse(Op op)
        {
            switch (op)
            {
                case Op::BEQ: return Op::BNE;
                case Op::BNE: return Op::BEQ;
                case Op::BLT: return Op::BGE;
                case Op::BGE: return Op::BLT;
                case Op::BGT: return Op::BLE;
                case Op::BLE: return Op::BGT;
                case Op::BLTU: return Op::BGEU;
                case Op::BGEU: return Op::BLTU;
                case Op::BGTU: return Op::BLEU;
                case Op::BLEU: return Op::BGTU;
                default: ERROR("Invalid conditional branch: %d", static_cast<int>(op));
            }
        }

        Instr* machine(MInstruction* inst)
        {
            ASSERT(inst->kind == InstKind::TARGET);
            auto* i = static_cast<Instr*>(inst);
            ASSERT(!i->fiop && !i->incomingArg);
            return i;
        }

        // Sum upper bounds in layout order. Compression, copy removal and
        // linker relaxation can only reduce the distance between two labels.
        int maxBytes(const Instr& inst)
        {
            if (opType(inst.op) == OpType::B) return 12;
            switch (inst.op)
            {
                case Op::LI:
                    return inst.imme >= std::numeric_limits<int32_t>::min() &&
                                   inst.imme <= std::numeric_limits<int32_t>::max()
                               ? 8
                               : 32;
                case Op::LA:
                case Op::JAL:
                case Op::CALL:
                case Op::ZEXT_W: return 8;
                default: return 4;
            }
        }

        bool isLoad(Op op) { return op == Op::LW || op == Op::LD || op == Op::FLW || op == Op::FLD; }

        bool isJump(const Instr& inst) { return inst.op == Op::JAL && inst.rd.rId == 0; }
    }  // namespace

    void CodeGen::generateAssembly() { emitELF("\t.attribute stack_align, 16", Targeting::RV64::InstrAdapter{}); }

    void CodeGen::printBlockName(int id) { out_ << ".L" << cur_func_->name << "_" << id; }

    int CodeGen::instructionBytes(MInstruction* inst) const { return maxBytes(*machine(inst)); }

    void CodeGen::printJump(int target, int64_t distance)
    {
        if (distance >= -1048576 && distance <= 1048574)
        {
            out_ << "\tj\t";
            return printBlockName(target);
        }
        out_ << "1:\tauipc\tt6, %pcrel_hi(";
        printBlockName(target);
        out_ << ")\n\tjalr\tx0, %pcrel_lo(1b)(t6)";
    }

    void CodeGen::printBranch(MInstruction* mi, int target, bool invert, int64_t distance)
    {
        const auto& inst = *machine(mi);
        if (isJump(inst))
            printJump(target, distance);
        else
            printConditional(inst, invert ? inverse(inst.op) : inst.op, target, distance);
        out_ << '\n';
    }

    void CodeGen::printConditional(const Instr& inst, Operator op, int target, int64_t distance)
    {
        bool far = distance < -4096 || distance > 4094;
        out_ << '\t' << mnemonic(far ? inverse(op) : op) << '\t';
        printOperand(inst.rs1);
        out_ << ", ";
        printOperand(inst.rs2);
        out_ << ", ";
        if (!far) return printBlockName(target);
        out_ << "2f\n";
        printJump(target, distance - 4);
        out_ << "\n2:";
    }

    void CodeGen::printInstruction(MInstruction* inst)
    {
        printOp(inst);
        out_ << '\n';
    }

    void CodeGen::printOp(MInstruction* inst)
    {
        const auto& i = *machine(inst);
        if (i.op == Op::RET || i.op == Op::TRAP)
        {
            out_ << '\t' << mnemonic(i.op);
            return;
        }

        out_ << '\t' << (i.op == Op::ADDI && i.isCopy() ? "mv" : mnemonic(i.op)) << '\t';
        if (i.op == Op::CALL)
        {
            out_ << i.func_name;
            return;
        }

        const auto form  = opType(i.op);
        const bool store = form == OpType::S;
        printOperand(store ? i.rs1 : i.rd);
        out_ << ", ";
        if (store || isLoad(i.op) || i.op == Op::JALR)
        {
            printImmediate(i);
            out_ << '(';
            printOperand(store ? i.rs2 : i.rs1);
            out_ << ')';
            return;
        }
        if (form == OpType::U || form == OpType::J) return printImmediate(i);

        printOperand(i.rs1);
        if (i.op == Op::FCVT_W_S) out_ << ", rtz";
        if (form == OpType::R2 || i.isCopy()) return;
        out_ << ", ";
        if (form == OpType::I) return printImmediate(i);
        printOperand(i.rs2);
        if (form != OpType::R4) return;
        out_ << ", ";
        printOperand(i.rs3);
    }

    void CodeGen::printImmediate(const Instr& inst)
    {
        if (inst.use_label)
            printOperand(inst.label);
        else
            out_ << inst.imme;
    }

    void CodeGen::printOperand(const Register& reg)
    {
#define X(name, alias, saver) #alias,
        static constexpr const char* names[] = {RV64_REGS};
#undef X
        ASSERT(!reg.isVreg && reg.rId < 64);
        out_ << names[reg.rId];
    }

    void CodeGen::printOperand(const Label& label)
    {
        if (!label.is_data) return printBlockName(label.jmp_label);
        if (label.is_la)
            out_ << label.name;
        else
            out_ << (label.is_hi ? "%hi(" : "%lo(") << label.name << ')';
    }

    void CodeGen::printOperand(BE::Operand* op)
    {
        if (op->ot == Operand::Type::REG) return printOperand(static_cast<RegOperand*>(op)->reg);
        if (op->ot == Operand::Type::IMMI32)
            out_ << static_cast<I32Operand*>(op)->val;
        else
            ERROR("Unexpected operand in RV64 assembly: %d", static_cast<int>(op->ot));
    }

}  // namespace BE::RV64
