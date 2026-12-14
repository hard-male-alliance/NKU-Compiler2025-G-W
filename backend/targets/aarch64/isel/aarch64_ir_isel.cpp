#include <backend/targets/aarch64/isel/aarch64_ir_isel.h>
#include <backend/isel/division.h>
#include <cmath>
#include <cstdlib>
#include <cstring>

namespace BE::AArch64
{
    namespace
    {
        Operator arithmetic(ME::Operator op)
        {
            using Op = ME::Operator;
            switch (op)
            {
                case Op::ADD: return Operator::ADD;
                case Op::SUB: return Operator::SUB;
                case Op::MUL: return Operator::MUL;
                case Op::DIV:
                case Op::MOD: return Operator::SDIV;
                case Op::FADD: return Operator::FADD;
                case Op::FSUB: return Operator::FSUB;
                case Op::FMUL: return Operator::FMUL;
                case Op::FDIV: return Operator::FDIV;
                case Op::BITAND: return Operator::AND;
                case Op::BITXOR: return Operator::EOR;
                case Op::SHL: return Operator::LSL;
                case Op::ASHR: return Operator::ASR;
                case Op::LSHR: return Operator::LSR;
                default: ERROR("Unsupported AArch64 arithmetic opcode %d", static_cast<int>(op));
            }
        }

        Cond predicate(ME::ICmpOp op)
        {
            using C = ME::ICmpOp;
            switch (op)
            {
                case C::EQ: return Cond::EQ;
                case C::NE: return Cond::NE;
                case C::UGT: return Cond::HI;
                case C::UGE: return Cond::HS;
                case C::ULT: return Cond::LO;
                case C::ULE: return Cond::LS;
                case C::SGT: return Cond::GT;
                case C::SGE: return Cond::GE;
                case C::SLT: return Cond::LT;
                case C::SLE: return Cond::LE;
            }
            ERROR("Unknown integer predicate %d", static_cast<int>(op));
        }

        // Unordered sets NZCV=0011: LO and LS, unlike LT and LE, exclude NaNs.
        Cond predicate(ME::FCmpOp op)
        {
            using C = ME::FCmpOp;
            switch (op)
            {
                case C::OEQ:
                case C::UEQ: return Cond::EQ;
                case C::ONE:
                case C::UNE: return Cond::NE;
                case C::OGT: return Cond::GT;
                case C::OGE: return Cond::GE;
                case C::OLT: return Cond::LO;
                case C::OLE: return Cond::LS;
                case C::ORD: return Cond::VC;
                case C::UGT: return Cond::HI;
                case C::UGE: return Cond::HS;
                case C::ULT: return Cond::LT;
                case C::ULE: return Cond::LE;
                case C::UNO: return Cond::VS;
            }
            ERROR("Unknown floating-point predicate %d", static_cast<int>(op));
        }

        int scaleShift(int64_t scale)
        {
            if (scale <= 0 || (scale & (scale - 1))) return -1;
            int shift = 0;
            while (scale > 1)
            {
                scale >>= 1;
                ++shift;
            }
            return shift;
        }
    }  // namespace

    void IRIsel::constant(Register dst, int64_t bits)
    {
        if (dst.dt->dt == DataType::Type::INT) return materialize(block->insts, dst, bits);

        // A floating immediate has four fraction bits and an exponent in [-3, 4].
        const auto word     = static_cast<uint32_t>(bits);
        const auto exponent = (word >> 23) & 255;
        if (dst.dt == F32 && exponent >= 124 && exponent <= 131 && (word & 0x7ffff) == 0)
        {
            float literal;
            std::memcpy(&literal, &word, sizeof(literal));
            emit(new Instr(Operator::FMOV, {r(dst), new F32Operand(literal)}));
            return;
        }

        auto src = dst.dt == F32 ? PR::wzr : PR::xzr;
        if (bits != 0)
        {
            src = getVReg(src.dt);
            materialize(block->insts, src, bits);
        }
        emit(new Instr(Operator::FMOV, {r(dst), r(src)}));
    }

    void IRIsel::global(Register dst, const std::string& name)
    {
        emit(new Instr(Operator::LA, {r(dst), new SymbolOperand(name)}));
    }

    void IRIsel::copy(Register dst, Register src)
    {
        if (dst == src) return;
        const auto op = dst.dt->dt == DataType::Type::FLOAT ? Operator::FMOV : Operator::MOV;
        emit(new Instr(op, {r(dst), r(src)}));
    }

    void IRIsel::dividePower(Register dst, Register x, int shift)
    {
        // Bias negatives by 2^shift - 1 so ASR truncates towards zero.
        auto bias = x;
        if (shift > 1)
        {
            bias = getVReg(I32);
            emit(new Instr(Operator::ASR, {r(bias), r(x), imm(31)}));
        }
        emit(new Instr(Operator::ADD_LSR, {r(dst), r(x), r(bias), imm(32 - shift)}));
        emit(new Instr(Operator::ASR, {r(dst), r(dst), imm(shift)}));
    }

    void IRIsel::divideReciprocal(Register dst, Register x, int64_t d)
    {
        const auto [m, k]     = reciprocal(d);
        const auto multiplier = getVReg(m <= INT32_MAX ? I32 : I64);
        materialize(block->insts, multiplier, m);
        auto product = getVReg(I64);
        if (m <= INT32_MAX)
            emit(new Instr(Operator::SMULL, {r(product), r(x), r(multiplier)}));
        else
        {
            emit(new Instr(Operator::SXTW, {r(product), r(x)}));
            emit(new Instr(Operator::MUL, {r(product), r(product), r(multiplier)}));
        }
        emit(new Instr(Operator::ASR, {r(product), r(product), imm(k)}));
        // The shifted product fits the W view of the same physical register.
        product.dt = I32;
        emit(new Instr(Operator::ADD_LSR, {r(dst), r(product), r(x), imm(31)}));
    }

    void IRIsel::divide(Register dst, Register x, int64_t divisor, bool remainder)
    {
        const auto d = std::abs(divisor);
        if (d == 1)
        {
            if (remainder) return constant(dst, 0);
            if (divisor > 0) return copy(dst, x);
            emit(new Instr(Operator::SUB, {r(dst), r(PR::wzr), r(x)}));
            return;
        }

        const auto q     = remainder || divisor < 0 ? getVReg(I32) : dst;
        const auto shift = scaleShift(d);
        if (shift > 0)
            dividePower(q, x, shift);
        else
            divideReciprocal(q, x, d);

        if (remainder && shift > 0)
            emit(new Instr(Operator::SUB_LSL, {r(dst), r(x), r(q), imm(shift)}));
        else if (remainder)
        {
            auto factor = getVReg(I32);
            materialize(block->insts, factor, d);
            emit(new Instr(Operator::MSUB, {r(dst), r(q), r(factor), r(x)}));
        }
        else if (divisor < 0)
            emit(new Instr(Operator::SUB, {r(dst), r(PR::wzr), r(q)}));
    }

    bool IRIsel::immediate(Operator op, Register dst, Register lhs, int64_t rhs)
    {
        switch (op)
        {
            case Operator::ADD:
            case Operator::SUB:
                if (rhs < -0xffffff || rhs > 0xffffff) return false;
                addOffset(block->insts, dst, lhs, op == Operator::ADD ? rhs : -rhs, PR::x17);
                return true;
            case Operator::MUL:
                op  = Operator::LSL;
                rhs = scaleShift(rhs);
                break;
            case Operator::AND:
                // A contiguous mask of low bits is a logical immediate.
                if (rhs <= 0 || (rhs & (rhs + 1))) return false;
                emit(new Instr(op, {r(dst), r(lhs), imm(rhs)}));
                return true;
            case Operator::LSL:
            case Operator::ASR:
            case Operator::LSR: break;
            default: return false;
        }
        if (rhs < 0 || rhs >= dst.dt->getDataWidth() * 8) return false;
        if (rhs == 0)
            copy(dst, lhs);
        else
            emit(new Instr(op, {r(dst), r(lhs), imm(rhs)}));
        return true;
    }

    void IRIsel::visit(ME::ArithmeticInst& inst)
    {
        const auto op    = arithmetic(inst.opcode);
        auto*      left  = inst.lhs;
        auto*      right = inst.rhs;
        if ((op == Operator::ADD || op == Operator::MUL) && left->getType() == ME::OperandType::IMMEI32)
            std::swap(left, right);

        const auto dst = reg(inst.res, inst.dt);
        if (op == Operator::FSUB && left->getType() == ME::OperandType::IMMEF32)
        {
            float c = static_cast<ME::ImmeF32Operand*>(left)->value;
            if (c == 0.0f && std::signbit(c)) return emit(new Instr(Operator::FNEG, {r(dst), r(value(right, F32))}));
        }
        if (op == Operator::SUB && left->getType() == ME::OperandType::IMMEI32 &&
            !static_cast<ME::ImmeI32Operand*>(left)->value)
        {
            auto zero = dst.dt == I32 ? PR::wzr : PR::xzr;
            return emit(new Instr(Operator::SUB, {r(dst), r(zero), r(value(right, inst.dt))}));
        }
        const auto lhs = value(left, inst.dt);
        if (auto* c = dynamic_cast<ME::ImmeI32Operand*>(right))
        {
            if (op == Operator::SDIV && c->value && dst.dt == I32)
                return divide(dst, lhs, c->value, inst.opcode == ME::Operator::MOD);
            if (immediate(op, dst, lhs, c->value)) return;
        }
        const auto rhs = value(right, inst.dt);
        if (inst.opcode == ME::Operator::MOD)
        {
            const auto quotient = getVReg(dst.dt);
            emit(new Instr(Operator::SDIV, {r(quotient), r(lhs), r(rhs)}));
            emit(new Instr(Operator::MSUB, {r(dst), r(quotient), r(rhs), r(lhs)}));
            return;
        }
        emit(new Instr(op, {r(dst), r(lhs), r(rhs)}));
    }

    Cond IRIsel::compare(ME::IcmpInst& inst)
    {
        auto  lhs = value(inst.lhs, inst.dt);
        auto* c   = dynamic_cast<ME::ImmeI32Operand*>(inst.rhs);
        if (c && fitsAddImm(c->value))
            emit(new Instr(Operator::CMP, {r(lhs), imm(c->value)}));
        else
            emit(new Instr(Operator::CMP, {r(lhs), r(value(inst.rhs, inst.dt))}));
        return predicate(inst.cond);
    }

    Cond IRIsel::compare(ME::FcmpInst& inst)
    {
        auto       lhs      = value(inst.lhs, inst.dt);
        auto*      c        = dynamic_cast<ME::ImmeF32Operand*>(inst.rhs);
        const bool mergeNaN = inst.cond == ME::FCmpOp::ONE || inst.cond == ME::FCmpOp::UEQ;
        if (c && c->value == 0 && !mergeNaN)
        {
            emit(new Instr(Operator::FCMP, {r(lhs), imm(0)}));
            return predicate(inst.cond);
        }

        auto rhs = value(inst.rhs, inst.dt);
        emit(new Instr(Operator::FCMP, {r(lhs), r(rhs)}));
        // For ONE/UEQ only, treat unordered like equality by forcing Z=1.
        if (mergeNaN) emit(new Instr(Operator::FCCMP, {r(lhs), r(rhs), imm(4), cc(Cond::VC)}));
        return predicate(inst.cond);
    }

    void IRIsel::visit(ME::IcmpInst& inst)
    {
        const auto cond = compare(inst);
        emit(new Instr(Operator::CSET, {r(reg(inst.res, I32)), cc(cond)}));
    }

    void IRIsel::visit(ME::FcmpInst& inst)
    {
        const auto cond = compare(inst);
        emit(new Instr(Operator::CSET, {r(reg(inst.res, I32)), cc(cond)}));
    }

    void IRIsel::visit(ME::FP2SIInst& inst)
    {
        emit(new Instr(Operator::FCVTZS, {r(reg(inst.dest, I32)), r(value(inst.src, F32))}));
    }

    void IRIsel::visit(ME::SI2FPInst& inst)
    {
        emit(new Instr(Operator::SCVTF, {r(reg(inst.dest, F32)), r(value(inst.src, I32))}));
    }

    void IRIsel::visit(ME::ZextInst& inst)
    {
        auto src = value(inst.src, inst.from);
        auto dst = reg(inst.dest, inst.to);
        if (src.dt == dst.dt) return copy(dst, src);
        emit(new Instr(Operator::UXTW, {r(dst), r(src)}));
    }

    void IRIsel::access(Operator op, Register data, Address addr)
    {
        if (addr.frameIndex >= 0)
        {
            emit(new Instr(op, {r(data), new FrameIndexOperand(addr.frameIndex), imm(addr.offset)}));
            return;
        }
        if (op == Operator::ADD) return addOffset(block->insts, data, addr.base, addr.offset, PR::x17);
        memory(block->insts, op, data, addr.base, addr.offset, PR::x17);
    }

    void IRIsel::address(Register dst, Address addr) { access(Operator::ADD, dst, addr); }
    void IRIsel::load(Register dst, Address addr) { access(Operator::LDR, dst, addr); }
    void IRIsel::store(Register src, Address addr) { access(Operator::STR, src, addr); }

    void IRIsel::indexed(Register dst, Register base, Register index, int64_t scale)
    {
        const int shift = scaleShift(scale);
        if (shift >= 0 && shift <= 4)
        {
            emit(new Instr(Operator::ADD, {r(dst), r(base), r(index), imm(shift)}));
            return;
        }

        if (index.dt == I32)
        {
            auto wide = getVReg(I64);
            emit(new Instr(Operator::SXTW, {r(wide), r(index)}));
            index = wide;
        }
        const auto stride = getVReg(I64);
        materialize(block->insts, stride, scale);
        emit(new Instr(Operator::MADD, {r(dst), r(index), r(stride), r(base)}));
    }

    void IRIsel::allocate(Register dst, Register count, int width)
    {
        const auto size = getVReg(I64);
        emit(new Instr(Operator::UXTW, {r(size), r(count)}));
        emit(new Instr(Operator::LSL, {r(size), r(size), imm(scaleShift(width))}));
        emit(new Instr(Operator::ADD, {r(size), r(size), imm(15)}));
        emit(new Instr(Operator::AND, {r(size), r(size), imm(-16)}));
        emit(new Instr(Operator::SUB, {r(PR::sp), r(PR::sp), r(size)}));
        // The outgoing area follows SP even while the fixed frame stays anchored at x29.
        addOffset(block->insts, dst, PR::sp, func->frameInfo.getParamAreaSize(), PR::x17);
    }

    void IRIsel::saveStack(Register dst) { copy(dst, PR::sp); }
    void IRIsel::restoreStack(Register src) { copy(PR::sp, src); }
    void IRIsel::trap() { emit(new Instr(Operator::BRK, {imm(1)})); }

    void IRIsel::jump(uint32_t label) { emit(new Instr(Operator::B, {new LabelOperand(label)})); }

    void IRIsel::branch(ME::Operand* cond, ME::Instruction* cmp, uint32_t yes, uint32_t no)
    {
        auto* integer = dynamic_cast<ME::IcmpInst*>(cmp);
        auto* rhs     = integer ? dynamic_cast<ME::ImmeI32Operand*>(integer->rhs) : nullptr;
        auto* label   = new LabelOperand(yes);
        if (!cmp)
            emit(new Instr(Operator::CBNZ, {r(value(cond, I32)), label}));
        else if (rhs && rhs->value == 0 && (integer->cond == ME::ICmpOp::EQ || integer->cond == ME::ICmpOp::NE))
        {
            const auto branchOp = integer->cond == ME::ICmpOp::EQ ? Operator::CBZ : Operator::CBNZ;
            emit(new Instr(branchOp, {r(value(integer->lhs, integer->dt)), label}));
        }
        else
        {
            const auto flags = integer ? compare(*integer) : compare(*static_cast<ME::FcmpInst*>(cmp));
            emit(new Instr(Operator::BCOND, {cc(flags), label}));
        }
        jump(no);
    }

    void IRIsel::outgoing(Register src, int offset)
    {
        emit(new Instr(Operator::STR, {r(src), new MemOperand(PR::sp, offset)}));
    }

    void IRIsel::call(const std::string& name, int gprs, int fprs, DataType* result)
    {
        auto* inst   = new Instr(Operator::BL, {new SymbolOperand(name)});
        inst->gprs   = gprs;
        inst->fprs   = fprs;
        inst->result = result;
        emit(inst);
    }

    void IRIsel::ret(DataType* result)
    {
        auto* inst   = new Instr(Operator::RET);
        inst->result = result;
        emit(inst);
    }
}  // namespace BE::AArch64
