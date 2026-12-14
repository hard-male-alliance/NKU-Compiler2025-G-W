#include <backend/targets/aarch64/aarch64_defs.h>
#include <algorithm>

namespace BE::AArch64
{
    const char* conditionName(Cond cond)
    {
        static constexpr const char* names[] = {
            "eq", "ne", "hs", "lo", "mi", "pl", "vs", "vc", "hi", "ls", "ge", "lt", "gt", "le"};
        return names[static_cast<unsigned>(cond)];
    }

    void materialize(Sequence& out, Register dst, int64_t value)
    {
        const auto parts = decomposeImm64(value);
        const auto end   = parts.begin() + dst.dt->getDataWidth() / 2;
        // MOVN starts with ones instead of zeroes in all untouched lanes.
        const bool     negate = std::count(parts.begin(), end, A64_IMM16_MASK) > std::count(parts.begin(), end, 0u);
        const unsigned fill   = negate ? A64_IMM16_MASK : 0;
        Operator       op     = negate ? Operator::MOVN : Operator::MOVZ;
        for (auto it = parts.begin(); it != end; ++it)
        {
            if (*it == fill) continue;
            const int      shift = (it - parts.begin()) * A64_IMM16_SHIFT;
            const unsigned lane  = op == Operator::MOVN ? *it ^ A64_IMM16_MASK : *it;
            out.push_back(new Instr(op, {r(dst), imm(lane), imm(shift)}));
            op = Operator::MOVK;
        }
        if (op != Operator::MOVK) out.push_back(new Instr(op, {r(dst), imm(0)}));
    }

    void addOffset(Sequence& out, Register dst, Register base, int64_t offset, Register temp)
    {
        if (offset == 0)
        {
            if (!(dst == base)) out.push_back(new Instr(Operator::MOV, {r(dst), r(base)}));
            return;
        }

        const uint64_t magnitude = offset < 0 ? 0u - static_cast<uint64_t>(offset) : static_cast<uint64_t>(offset);
        if (magnitude > 0xffffff)
        {
            materialize(out, temp, offset);
            out.push_back(new Instr(Operator::ADD, {r(dst), r(base), r(temp)}));
            return;
        }

        const Operator op = offset < 0 ? Operator::SUB : Operator::ADD;
        const int      hi = magnitude & 0xfff000, lo = magnitude & A64_IMM12_MASK;
        if (hi) out.push_back(new Instr(op, {r(dst), r(base), imm(hi)}));
        if (lo) out.push_back(new Instr(op, {r(dst), r(hi ? dst : base), imm(lo)}));
    }

    void memory(Sequence& out, Operator op, Register data, Register base, int64_t offset, Register temp)
    {
        const int width = data.dt->getDataWidth();
        if (!fitsUnsignedScaledOffset(offset, width) && (offset < -256 || offset > 255))
        {
            // Fold the low page displacement into the scaled memory access.
            const int low = offset % width == 0 ? offset & A64_IMM12_MASK : 0;
            addOffset(out, temp, base, offset - low, temp);
            offset = low;
            base   = temp;
        }
        out.push_back(new Instr(op, {r(data), new MemOperand(base, offset)}));
    }

    std::string getOpInfoAsm(Operator op)
    {
        switch (op)
        {
#define X(n, t, a) \
    case Operator::n: return a;
            A64_INSTS
#undef X
            default: ERROR("Unknown AArch64 opcode: %d", static_cast<int>(op));
        }
    }

    OpType getOpInfoType(Operator op)
    {
        switch (op)
        {
#define X(n, t, a) \
    case Operator::n: return OpType::t;
            A64_INSTS
#undef X
            default: ERROR("Unknown AArch64 opcode: %d", static_cast<int>(op));
        }
    }
}  // namespace BE::AArch64
