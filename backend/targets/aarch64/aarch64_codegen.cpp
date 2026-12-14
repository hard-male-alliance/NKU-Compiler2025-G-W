#include <backend/targets/aarch64/aarch64_codegen.h>
#include <backend/targets/aarch64/aarch64_instr_adapter.h>
#include <charconv>
#include <cstdlib>

namespace BE::AArch64
{
    namespace
    {
        Instr& machine(MInstruction* inst)
        {
            if (inst->kind != InstKind::TARGET)
                ERROR("Unexpanded AArch64 pseudo-instruction %d", static_cast<int>(inst->kind));
            return *static_cast<Instr*>(inst);
        }

        // Maximum encoded size, including a possible long-branch expansion.
        int maxSize(const Instr& inst)
        {
            if (inst.op == Operator::LA) return 8;
            if (getOpInfoType(inst.op) != OpType::L) return 4;
            return inst.op == Operator::B ? 12 : 16;
        }

        Cond branchCondition(const Instr& branch)
        {
            switch (branch.op)
            {
                case Operator::BCOND: return static_cast<CondOperand*>(branch.operands[0])->cond;
                case Operator::BEQ: return Cond::EQ;
                case Operator::BNE: return Cond::NE;
                case Operator::BLT: return Cond::LT;
                case Operator::BLE: return Cond::LE;
                case Operator::BGT: return Cond::GT;
                case Operator::BGE: return Cond::GE;
                default: ERROR("Invalid AArch64 branch opcode %d", static_cast<int>(branch.op));
            }
        }
    }  // namespace

    void Codegen::generateAssembly() { emitELF("\t.arch armv8-a", Targeting::AArch64::InstrAdapter{}); }

    std::string Codegen::label(int id) const { return ".L" + cur_func_->name + "_" + std::to_string(id); }

    int Codegen::instructionBytes(MInstruction* inst) const { return maxSize(machine(inst)); }

    void Codegen::printAddress(Register reg, const std::string& symbol)
    {
        out_ << "\tadrp ";
        printOperand(reg);
        out_ << ", " << symbol << "\n\tadd ";
        printOperand(reg);
        out_ << ", ";
        printOperand(reg);
        out_ << ", :lo12:" << symbol << '\n';
    }

    void Codegen::printCondition(const Instr& inst, bool invert)
    {
        if (inst.op == Operator::CBZ || inst.op == Operator::CBNZ)
        {
            out_ << ((inst.op == Operator::CBZ) != invert ? "\tcbz " : "\tcbnz ");
            printOperand(inst.operands[0]);
            out_ << ", ";
            return;
        }
        const auto cond = branchCondition(inst);
        out_ << "\tb." << conditionName(invert ? inverse(cond) : cond) << ' ';
    }

    void Codegen::printBranch(MInstruction* mi, int target, bool invert, int64_t delta)
    {
        const auto& inst        = machine(mi);
        const auto  name        = label(target);
        const auto  distance    = std::abs(delta);
        const bool  conditional = inst.op != Operator::B;
        if (conditional && distance < (1 << 20))
        {
            printCondition(inst, invert);
            out_ << name << '\n';
            return;
        }

        if (conditional)
        {
            printCondition(inst, !invert);
            out_ << "1f\n";
        }
        if (distance < (1 << 27) - 4)
            out_ << "\tb " << name << '\n';
        else
        {
            printAddress(PR::x16, name);
            out_ << "\tbr x16\n";
        }
        if (conditional) out_ << "1:\n";
    }

    void Codegen::printInstruction(MInstruction* inst)
    {
        const auto& target = machine(inst);
        const auto  op     = target.op;
        const auto& args   = target.operands;
        if (op == Operator::LA)
            return printAddress(static_cast<RegOperand*>(args[0])->reg, static_cast<SymbolOperand*>(args[1])->name);
        if (op == Operator::INCOMING || op == Operator::FILOAD || op == Operator::FISTORE)
            ERROR("Unresolved AArch64 stack reference in %s", cur_func_->name.c_str());

        out_ << '\t' << getOpInfoAsm(op);
        if ((op == Operator::LDR || op == Operator::STR) && args.size() > 2)
        {
            out_ << ' ';
            printOperand(args[0]);
            out_ << ", [";
            printOperand(args[1]);
            out_ << (args.size() == 3 ? ", :lo12:" : ", ");
            printOperand(args[2]);
            if (args.size() == 4)
            {
                out_ << (args[2]->dt == I32 ? ", sxtw " : ", lsl ");
                printOperand(args[3]);
            }
            out_ << "]\n";
            return;
        }
        for (size_t i = 0; i < args.size(); ++i)
        {
            out_ << (i ? ", " : " ");
            if (i == 2 && (op == Operator::MOVK || op == Operator::MOVZ || op == Operator::MOVN)) out_ << "lsl ";
            if (i == 3 && op == Operator::ADD_LSR) out_ << "lsr ";
            if (i == 3 && op == Operator::SUB_LSL) out_ << "lsl ";
            if (i == 3 && op == Operator::ADD) out_ << (args[2]->dt == I32 ? "sxtw " : "lsl ");
            if (op == Operator::FCMP && dynamic_cast<ImmeOperand*>(args[i]))
                out_ << "#0.0";
            else
                printOperand(args[i]);
        }
        out_ << '\n';
    }

    void Codegen::printOperand(const Register& reg)
    {
        if (reg.isVreg) ERROR("Unallocated AArch64 register %u in %s", reg.rId, cur_func_->name.c_str());
        out_ << formatPhysReg(reg, reg.dt);
    }

    void Codegen::printOperand(Operand* operand)
    {
        if (auto* value = dynamic_cast<RegOperand*>(operand)) return printOperand(value->reg);
        if (auto* value = dynamic_cast<ImmeOperand*>(operand))
            out_ << '#' << value->value;
        else if (auto* value = dynamic_cast<CondOperand*>(operand))
            out_ << conditionName(value->cond);
        // Quoting keeps valid function names such as fp and x29 distinct
        // from the register tokens of the integrated assembler.
        else if (auto* symbol = dynamic_cast<SymbolOperand*>(operand))
            out_ << '"' << symbol->name << '"';
        else if (auto* mem = dynamic_cast<MemOperand*>(operand))
        {
            out_ << '[';
            printOperand(mem->base);
            if (mem->offset) out_ << ", #" << mem->offset;
            out_ << ']';
        }
        else if (auto* fp = dynamic_cast<F32Operand*>(operand))
        {
            char buffer[32];
            auto end = std::to_chars(buffer, buffer + sizeof(buffer), fp->val, std::chars_format::fixed, 7).ptr;
            out_ << '#';
            out_.write(buffer, end - buffer);
        }
        else
            ERROR("Unknown AArch64 operand in %s", cur_func_->name.c_str());
    }
}  // namespace BE::AArch64
