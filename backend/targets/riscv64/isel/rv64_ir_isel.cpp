#include <backend/targets/riscv64/isel/rv64_ir_isel.h>
#include <backend/isel/division.h>

#include <cmath>

namespace BE::RV64
{
    namespace
    {
        using Op = Operator;

        ME::ImmeI32Operand* integer(ME::Operand* op)
        {
            return op->getType() == ME::OperandType::IMMEI32 ? static_cast<ME::ImmeI32Operand*>(op) : nullptr;
        }

        int shiftAmount(int64_t scale)
        {
            if (scale <= 0 || (scale & (scale - 1))) return -1;
            int bits = 0;
            while (scale > 1)
            {
                scale >>= 1;
                ++bits;
            }
            return bits;
        }

        Op binary(ME::Operator op, bool word)
        {
            using M = ME::Operator;
            switch (op)
            {
                case M::ADD: return word ? Op::ADDW : Op::ADD;
                case M::SUB: return word ? Op::SUBW : Op::SUB;
                case M::MUL: return word ? Op::MULW : Op::MUL;
                case M::DIV: return word ? Op::DIVW : Op::DIV;
                case M::MOD: return word ? Op::REMW : Op::REM;
                case M::SHL: return word ? Op::SLLW : Op::SLL;
                case M::ASHR: return word ? Op::SRAW : Op::SRA;
                case M::LSHR: return word ? Op::SRLW : Op::SRL;
                case M::BITAND: return Op::AND;
                case M::BITXOR: return Op::XOR;
                case M::FADD: return Op::FADD_S;
                case M::FSUB: return Op::FSUB_S;
                case M::FMUL: return Op::FMUL_S;
                case M::FDIV: return Op::FDIV_S;
                default: ERROR("Unexpected arithmetic operator %d", static_cast<int>(op));
            }
        }

        Op intBranch(ME::ICmpOp pred)
        {
            using P = ME::ICmpOp;
            switch (pred)
            {
                case P::EQ: return Op::BEQ;
                case P::NE: return Op::BNE;
                case P::SLT: return Op::BLT;
                case P::SGE: return Op::BGE;
                case P::SGT: return Op::BGT;
                case P::SLE: return Op::BLE;
                case P::ULT: return Op::BLTU;
                case P::UGE: return Op::BGEU;
                case P::UGT: return Op::BGTU;
                case P::ULE: return Op::BLEU;
            }
            ERROR("Unexpected integer predicate %d", static_cast<int>(pred));
        }

        Register returnValue(DataType* result) { return result ? ArgCursor(ABI::LP64D).next(result).reg : PR::x0; }
    }  // namespace

    void IRIsel::constant(Register dst, int64_t bits)
    {
        if (dst.dt->dt == DataType::Type::INT) return emit(createUInst(Op::LI, dst, bits));
        Register raw = PR::x0;
        if (bits)
        {
            raw = getVReg(dst.dt == F32 ? I32 : I64);
            emit(createUInst(Op::LI, raw, bits));
        }
        copy(dst, raw);
    }

    void IRIsel::global(Register dst, const std::string& name)
    {
        emit(createUInst(Op::LA, dst, Label(name, false, true)));
    }

    void IRIsel::copy(Register dst, Register src) { emit(moveReg(dst, src)); }

    void IRIsel::memory(Operator op, Register data, Address addr)
    {
        if (addr.frameIndex >= 0)
            addr.base = PR::sp;
        else if (!fitsI12(addr.offset))
        {
            Register disp = getVReg(I64);
            emit(createUInst(Op::LI, disp, addr.offset));
            if (op == Op::ADDI) return emit(createRInst(Op::ADD, data, addr.base, disp));
            Register base = getVReg(I64);
            emit(createRInst(Op::ADD, base, addr.base, disp));
            addr = {base};
        }

        Instr* inst =
            opType(op) == OpType::S ? createSInst(op, data, addr.base, 0) : createIInst(op, data, addr.base, 0);
        inst->imme = addr.offset;
        if (addr.frameIndex >= 0)
        {
            inst->fiop    = new FrameIndexOperand(addr.frameIndex);
            inst->use_ops = true;
        }
        emit(inst);
    }

    void IRIsel::address(Register dst, Address addr) { memory(Op::ADDI, dst, addr); }
    void IRIsel::load(Register dst, Address addr) { memory(loadOp(dst.dt), dst, addr); }
    void IRIsel::store(Register src, Address addr) { memory(storeOp(src.dt), src, addr); }

    Register IRIsel::scaled(Register index, int64_t scale)
    {
        if (scale == 1) return index;
        Register result = getVReg(I64);
        int      shift  = shiftAmount(scale);
        if (shift >= 0)
            emit(createIInst(Op::SLLI, result, index, shift));
        else
        {
            Register factor = getVReg(I64);
            constant(factor, scale);
            emit(createRInst(Op::MUL, result, index, factor));
        }
        return result;
    }

    void IRIsel::indexed(Register dst, Register base, Register index, int64_t scale)
    {
        // RV64 maintains i32 values sign-extended. Scale at XLEN so a
        // negative index and byte offsets beyond 2 GiB retain their value.
        emit(createRInst(Op::ADD, dst, base, scaled(index, scale)));
    }

    void IRIsel::allocate(Register dst, Register count, int width)
    {
        Register bytes  = scaled(count, width);
        Register padded = getVReg(I64);
        Register size   = getVReg(I64);
        emit(createIInst(Op::ADDI, padded, bytes, 15));
        emit(createIInst(Op::ANDI, size, padded, -16));
        emit(createRInst(Op::SUB, PR::sp, PR::sp, size));
        // Calls always own the bottom of the current stack, including while
        // a tensor temporary is live.
        address(dst, {PR::sp, func->frameInfo.getParamAreaSize()});
    }

    void IRIsel::saveStack(Register dst) { copy(dst, PR::sp); }
    void IRIsel::restoreStack(Register src) { copy(PR::sp, src); }
    void IRIsel::trap() { emit(createIInst(Op::TRAP, PR::x0, PR::x0, 0)); }

    void IRIsel::outgoing(Register src, int offset)
    {
        memory(src.dt == I32 ? Op::SD : storeOp(src.dt), src, {PR::sp, offset});
    }

    void IRIsel::call(const std::string& name, int gprs, int fprs, DataType* result)
    {
        auto* inst = createCallInst(Op::CALL, name, gprs, fprs);
        inst->rd   = returnValue(result);
        emit(inst);
    }

    void IRIsel::ret(DataType* result)
    {
        auto* inst = createIInst(Op::RET, PR::x0, PR::ra, 0);
        inst->rs2  = returnValue(result);
        emit(inst);
    }

    void IRIsel::dividePower(Register dst, Register lhs, int shift, bool negative, bool remainder)
    {
        if (!shift)
        {
            if (remainder) return constant(dst, 0);
            if (negative) return emit(createRInst(Op::SUBW, dst, PR::x0, lhs));
            return copy(dst, lhs);
        }

        // The top k bits of a sign-extended i32 already encode the bias
        // (2^k - 1 for negative inputs, zero otherwise) for truncation.
        Register bias = getVReg(I32);
        Register sum  = getVReg(I32);
        emit(createIInst(Op::SRLI, bias, lhs, 64 - shift));
        emit(createRInst(Op::ADDW, sum, lhs, bias));
        Register result = remainder || negative ? getVReg(I32) : dst;
        if (!remainder)
        {
            emit(createIInst(Op::SRAIW, result, sum, shift));
            if (negative) emit(createRInst(Op::SUBW, dst, PR::x0, result));
            return;
        }

        const int64_t mask = -(int64_t{1} << shift);
        if (fitsI12(mask))
            emit(createIInst(Op::ANDI, result, sum, static_cast<int>(mask)));
        else
        {
            Register bits = getVReg(I32);
            constant(bits, mask);
            emit(createRInst(Op::AND, result, sum, bits));
        }
        emit(createRInst(Op::SUBW, dst, lhs, result));
    }

    void IRIsel::divideWord(Register dst, Register lhs, int64_t divisor, bool remainder)
    {
        const int64_t d     = divisor < 0 ? -divisor : divisor;
        int           shift = shiftAmount(d);
        if (shift >= 0) return dividePower(dst, lhs, shift, divisor < 0, remainder);

        // The signed 64-bit product is exact. Rounding the reciprocal up
        // biases negative quotients down by one, including exact multiples.
        auto [m, k]       = reciprocal(d);
        Register factor   = getVReg(I64);
        Register product  = getVReg(I64);
        Register sign     = getVReg(I32);
        Register approx   = getVReg(I32);
        Register quotient = remainder ? getVReg(I32) : dst;
        constant(factor, m);
        emit(createRInst(Op::MUL, product, lhs, factor));
        emit(createIInst(Op::SRAI, sign, lhs, 63));
        emit(createIInst(Op::SRAI, approx, product, k));
        if (!remainder && divisor < 0) std::swap(approx, sign);
        emit(createRInst(Op::SUBW, quotient, approx, sign));
        if (!remainder) return;

        Register denominator = getVReg(I32);
        Register multiple    = getVReg(I32);
        constant(denominator, d);
        emit(createRInst(Op::MULW, multiple, quotient, denominator));
        emit(createRInst(Op::SUBW, dst, lhs, multiple));
    }

    bool IRIsel::tryImmediate(Operator op, Register dst, Register lhs, int64_t rhs)
    {
        const bool word = dst.dt == I32;
        Op         selected;
        switch (op)
        {
            case Op::DIVW:
            case Op::REMW:
                if (!rhs) return false;
                divideWord(dst, lhs, rhs, op == Op::REMW);
                return true;
            case Op::SUB:
            case Op::SUBW: rhs = -rhs; [[fallthrough]];
            case Op::ADD:
            case Op::ADDW: selected = word ? Op::ADDIW : Op::ADDI; break;
            case Op::AND: selected = Op::ANDI; break;
            case Op::XOR: selected = Op::XORI; break;
            case Op::MUL:
            case Op::MULW:
                rhs = shiftAmount(rhs);
                if (rhs < 0) return false;
                [[fallthrough]];
            case Op::SLL:
            case Op::SLLW: selected = word ? Op::SLLIW : Op::SLLI; break;
            case Op::SRL:
            case Op::SRLW: selected = word ? Op::SRLIW : Op::SRLI; break;
            case Op::SRA:
            case Op::SRAW: selected = word ? Op::SRAIW : Op::SRAI; break;
            default: return false;
        }
        if (!fitsI12(rhs)) return false;
        if (selected == Op::SLLIW || selected == Op::SRLIW || selected == Op::SRAIW || selected == Op::SLLI ||
            selected == Op::SRLI || selected == Op::SRAI)
            rhs &= word ? 31 : 63;
        emit(createIInst(selected, dst, lhs, static_cast<int>(rhs)));
        return true;
    }

    void IRIsel::visit(ME::ArithmeticInst& inst)
    {
        auto  dst   = reg(inst.res, inst.dt);
        auto  op    = binary(inst.opcode, dst.dt == I32);
        auto* left  = inst.lhs;
        auto* right = inst.rhs;
        if (op == Op::FSUB_S && left->getType() == ME::OperandType::IMMEF32)
        {
            float x = static_cast<ME::ImmeF32Operand*>(left)->value;
            if (x == 0.0f && std::signbit(x)) return emit(createR2Inst(Op::FNEG_S, dst, value(right, F32)));
        }
        if (integer(left) &&
            (op == Op::ADD || op == Op::ADDW || op == Op::MUL || op == Op::MULW || op == Op::AND || op == Op::XOR))
            std::swap(left, right);

        Register lhs = value(left, inst.dt);
        if (auto* imm = integer(right); imm && tryImmediate(op, dst, lhs, imm->value)) return;
        emit(createRInst(op, dst, lhs, value(right, inst.dt)));
    }

    void IRIsel::visit(ME::IcmpInst& inst)
    {
        using P       = ME::ICmpOp;
        auto     pred = inst.cond;
        Register dst  = reg(inst.res, I32);
        Register lhs  = value(inst.lhs, inst.dt);
        if (pred == P::EQ || pred == P::NE)
        {
            Register diff = lhs;
            auto*    rhs  = integer(inst.rhs);
            if (!rhs || rhs->value != 0)
            {
                diff = getVReg(type(inst.dt));
                if (!rhs || !tryImmediate(Op::XOR, diff, lhs, rhs->value))
                    emit(createRInst(Op::XOR, diff, lhs, value(inst.rhs, inst.dt)));
            }
            if (pred == P::EQ) return emit(createIInst(Op::SLTIU, dst, diff, 1));
            return emit(createRInst(Op::SLTU, dst, PR::x0, diff));
        }
        const bool sign   = pred == P::SLT || pred == P::SLE || pred == P::SGT || pred == P::SGE;
        const bool swap   = pred == P::SGT || pred == P::SLE || pred == P::UGT || pred == P::ULE;
        const bool invert = pred == P::SGE || pred == P::SLE || pred == P::UGE || pred == P::ULE;
        Register   lt     = invert ? getVReg(I32) : dst;

        auto* imm = integer(inst.rhs);
        if (!swap && imm && fitsI12(imm->value))
            emit(createIInst(sign ? Op::SLTI : Op::SLTIU, lt, lhs, imm->value));
        else
        {
            Register rhs = value(inst.rhs, inst.dt);
            if (swap) std::swap(lhs, rhs);
            emit(createRInst(sign ? Op::SLT : Op::SLTU, lt, lhs, rhs));
        }
        if (invert) emit(createIInst(Op::XORI, dst, lt, 1));
    }

    // feq/flt/fle return false for unordered operands. Invert their result
    // only for the corresponding unordered predicate, folding the inversion
    // into the branch when there is no need to materialize the boolean.
    bool IRIsel::floatCompare(ME::FcmpInst& inst, Register dst)
    {
        using P    = ME::FCmpOp;
        Register a = value(inst.lhs, F32);
        Register b = value(inst.rhs, F32);
        switch (inst.cond)
        {
            case P::OEQ:
            case P::UNE: emit(createRInst(Op::FEQ_S, dst, a, b)); return inst.cond == P::UNE;
            case P::OLT:
            case P::UGE: emit(createRInst(Op::FLT_S, dst, a, b)); return inst.cond == P::UGE;
            case P::OLE:
            case P::UGT: emit(createRInst(Op::FLE_S, dst, a, b)); return inst.cond == P::UGT;
            case P::OGT:
            case P::ULE: emit(createRInst(Op::FLT_S, dst, b, a)); return inst.cond == P::ULE;
            case P::OGE:
            case P::ULT: emit(createRInst(Op::FLE_S, dst, b, a)); return inst.cond == P::ULT;
            case P::ONE:
            case P::UEQ:
            {
                Register lt = getVReg(I32);
                Register gt = getVReg(I32);
                emit(createRInst(Op::FLT_S, lt, a, b));
                emit(createRInst(Op::FLT_S, gt, b, a));
                emit(createRInst(Op::OR, dst, lt, gt));
                return inst.cond == P::UEQ;
            }
            case P::ORD:
            case P::UNO:
            {
                Register lhs = getVReg(I32);
                Register rhs = getVReg(I32);
                emit(createRInst(Op::FEQ_S, lhs, a, a));
                emit(createRInst(Op::FEQ_S, rhs, b, b));
                emit(createRInst(Op::AND, dst, lhs, rhs));
                return inst.cond == P::UNO;
            }
        }
        ERROR("Unexpected float predicate %d", static_cast<int>(inst.cond));
    }

    void IRIsel::visit(ME::FcmpInst& inst)
    {
        Register dst = reg(inst.res, I32);
        if (floatCompare(inst, dst)) emit(createIInst(Op::XORI, dst, dst, 1));
    }

    void IRIsel::visit(ME::FP2SIInst& inst)
    {
        emit(createR2Inst(Op::FCVT_W_S, reg(inst.dest, I32), value(inst.src, F32)));
    }

    void IRIsel::visit(ME::SI2FPInst& inst)
    {
        emit(createR2Inst(Op::FCVT_S_W, reg(inst.dest, F32), value(inst.src, ME::DataType::I32)));
    }

    void IRIsel::visit(ME::ZextInst& inst)
    {
        Register dst = reg(inst.dest, inst.to);
        Register src = value(inst.src, inst.from);
        if (inst.from == ME::DataType::I32 && inst.to == ME::DataType::I64)
            return emit(createR2Inst(Op::ZEXT_W, dst, src));
        if (inst.from == ME::DataType::I8) return emit(createIInst(Op::ANDI, dst, src, 255));
        copy(dst, src);
    }

    void IRIsel::jump(uint32_t label) { emit(createJInst(Op::JAL, PR::x0, Label(static_cast<int>(label)))); }

    void IRIsel::branch(ME::Operand* cond, ME::Instruction* cmp, uint32_t yes, uint32_t no)
    {
        Register lhs;
        Register rhs = PR::x0;
        Op       op  = Op::BNE;
        if (!cmp)
            lhs = value(cond, ME::DataType::I32);
        else if (cmp->opcode == ME::Operator::ICMP)
        {
            auto& icmp = *static_cast<ME::IcmpInst*>(cmp);
            lhs        = value(icmp.lhs, icmp.dt);
            rhs        = value(icmp.rhs, icmp.dt);
            op         = intBranch(icmp.cond);
        }
        else
        {
            lhs = getVReg(I32);
            if (floatCompare(*static_cast<ME::FcmpInst*>(cmp), lhs)) op = Op::BEQ;
        }
        emit(createBInst(op, lhs, rhs, Label(static_cast<int>(yes))));
        jump(no);
    }
}  // namespace BE::RV64
