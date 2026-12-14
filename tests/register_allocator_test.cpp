#include <backend/ra/linear_scan.h>
#include <backend/targets/aarch64/aarch64_instr_adapter.h>
#include <backend/targets/aarch64/aarch64_reg_info.h>
#include <random>
#include <tuple>

namespace
{
    using namespace BE;
    using namespace BE::AArch64;
    using Op = Operator;

    // Restrict both banks to force spills, even in a three-source MADD.
    struct Pool : Targeting::AArch64::RegInfo
    {
        std::vector<int> gpr, fpr;
        explicit Pool(int n) : gpr{0, 1, 19, 20}, fpr{0, 1, 8, 9}
        {
            gpr.resize(n);
            fpr.resize(n);
        }
        const std::vector<int>& intRegs() const override { return gpr; }
        const std::vector<int>& floatRegs() const override { return fpr; }
    };

    RegOperand* reg(Register r) { return new RegOperand(r); }

    Block& block(Function& f, uint32_t id)
    {
        auto* b = new Block(id);
        f.blocks.emplace(id, b);
        return *b;
    }

    // Replay the same legal path through the original and allocated MIR.
    // The oracle models register aliases and clobbers independently of the
    // adapter. Checking the entire call trace catches transient corruption.
    class Machine
    {
        using Key = std::tuple<bool, DataType::Type, uint32_t>;
        std::map<Key, uint64_t> values;
        std::map<int, uint64_t> slots;
        std::vector<uint64_t>   trace;
        bool                    allocated;

        Key key(Register r) const
        {
            ASSERT(!allocated || !r.isVreg);
            return {r.isVreg, r.dt->dt, r.rId};
        }

        static uint64_t narrow(Register r, uint64_t value)
        {
            return r.dt->dl == DataType::Length::B32 ? uint32_t(value) : value;
        }

        uint64_t read(Register r) const
        {
            auto it = values.find(key(r));
            if (it == values.end()) ERROR("Read of undefined %s", formatRegister(r).c_str());
            return narrow(r, it->second);
        }
        void write(Register r, uint64_t v) { values[key(r)] = narrow(r, v); }

        void call()
        {
            auto result = read(PR::x0) + 37 * read(PR::x1) + 31 * read(PR::s0) + 23 * read(PR::s1);
            trace.push_back(result);
            for (int id = 0; id < 32; ++id)
            {
                if (id < 19 || id > 28) values.erase(key(Register(id, I64)));
                if (id < 8 || id > 15) values.erase(key(Register(id, F64)));
            }
            write(PR::x0, result);
        }

        void execute(MInstruction* inst)
        {
            if (auto* st = dynamic_cast<FIStoreInst*>(inst))
            {
                slots[st->frameIndex] = read(st->src);
                return;
            }
            if (auto* ld = dynamic_cast<FILoadInst*>(inst)) return write(ld->dest, slots.at(ld->frameIndex));
            auto& target = *static_cast<Instr*>(inst);
            auto  r      = [&](int i) { return static_cast<RegOperand*>(target.operands.at(i))->reg; };
            auto  imm    = [&]() { return static_cast<ImmeOperand*>(target.operands.at(1))->value; };
            switch (target.op)
            {
                case Op::B:
                case Op::BNE: return;
                case Op::BL: return call();
                case Op::RET: return trace.push_back(read(PR::x0));
                case Op::MOVZ: return write(r(0), imm());
                case Op::MOVK: return write(r(0), (read(r(0)) & ~0xffffULL) | uint64_t(imm()));
                case Op::MOV:
                case Op::FMOV: return write(r(0), read(r(1)));
                case Op::MADD: return write(r(0), read(r(1)) * read(r(2)) + read(r(3)));
                default: ERROR("Unexpected opcode in allocator replay");
            }
        }

      public:
        explicit Machine(bool physical) : allocated(physical) {}

        std::vector<uint64_t> run(Function& f)
        {
            for (int id : {0, 2, 5, 11, 23, 5, 18, 23, 5, 11, 23, 29})
                for (auto* inst : f.blocks.at(id)->insts) execute(inst);
            return trace;
        }
    };

    void replay(unsigned seed, const Targeting::TargetRegInfo& pool)
    {
        std::mt19937 rng(seed);
        Function     f("mixed");
        auto&        entry = block(f, 0).insts;
        block(f, 2);
        auto&         body  = block(f, 5).insts;
        auto&         then  = block(f, 11).insts;
        auto&         other = block(f, 18).insts;
        auto&         join  = block(f, 23).insts;
        auto&         exit  = block(f, 29).insts;
        auto          x     = [](int i) { return Register(i, I64, true); };
        auto          w     = [](int i) { return Register(i, I32, true); };
        auto          s     = [](int i) { return Register(i, F32, true); };
        constexpr int count = 9;
        for (int i = 0; i < count; ++i)
        {
            entry.push_back(new Instr(Op::MOVZ, {reg(x(i)), new ImmeOperand(rng() & 65535)}));
            entry.push_back(new Instr(Op::FMOV, {reg(s(i)), reg(w(i))}));
        }
        auto pick = [&]() { return reg(x(rng() % count)); };
        for (int i = 0; i < 24; ++i) body.push_back(new Instr(Op::MADD, {pick(), pick(), pick(), pick()}));
        body.push_back(new Instr(Op::BNE, {new LabelOperand(18)}));
        then.push_back(new Instr(Op::MOV, {reg(PR::w0), reg(w(1))}));
        then.push_back(new Instr(Op::FMOV, {reg(PR::s0), reg(s(4))}));
        then.push_back(new Instr(Op::MADD, {reg(x(2)), reg(x(0)), reg(x(1)), reg(x(2))}));
        then.push_back(new Instr(Op::MOV, {reg(PR::x1), reg(x(2))}));
        then.push_back(new Instr(Op::FMOV, {reg(PR::s1), reg(s(3))}));
        auto* call = new Instr(Op::BL, {new SymbolOperand("sink")});
        call->gprs = call->fprs = 2;
        call->result            = I64;
        then.push_back(call);
        then.push_back(new Instr(Op::MOV, {reg(x(0)), reg(PR::x0)}));
        then.push_back(new Instr(Op::B, {new LabelOperand(23)}));
        other.push_back(new Instr(Op::MOVK, {reg(x(2)), new ImmeOperand(4242)}));
        other.push_back(new Instr(Op::FMOV, {reg(s(3)), reg(w(2))}));
        join.push_back(new Instr(Op::BNE, {new LabelOperand(5)}));
        for (int i = 0; i < count; ++i)
        {
            exit.push_back(new Instr(Op::FMOV, {reg(w(count)), reg(s(i))}));
            exit.push_back(new Instr(Op::MADD, {reg(x(0)), reg(x(i)), reg(x(count)), reg(x(0))}));
        }
        exit.push_back(new Instr(Op::MOV, {reg(PR::x0), reg(x(0))}));
        auto* ret   = new Instr(Op::RET);
        ret->result = I64;
        exit.push_back(ret);

        auto expected = Machine(false).run(f);
        RA::LinearScanRA().allocateFunction(f, pool);
        if (Machine(true).run(f) != expected) ERROR("Incorrect live range, seed %u", seed);
    }

    void lifetimeHole()
    {
        // The fallthrough contains a call but does not use v. Even with
        // just one caller-saved register, the other path needs no spill.
        Function f("hole");
        auto&    a = block(f, 0).insts;
        auto&    b = block(f, 7).insts;
        auto&    c = block(f, 12).insts;
        auto     v = getVReg(I64);
        a.push_back(new Instr(Op::MOVZ, {reg(v), new ImmeOperand(9)}));
        a.push_back(new Instr(Op::BNE, {new LabelOperand(12)}));
        b.push_back(new Instr(Op::BL, {new SymbolOperand("sink")}));
        b.push_back(new Instr(Op::RET));
        c.push_back(new Instr(Op::MOV, {reg(PR::x0), reg(v)}));
        c.push_back(new Instr(Op::RET));
        RA::LinearScanRA().allocateFunction(f, Pool(1));
        ASSERT(f.frameInfo.calculateOffsets() == 0);
    }

    void reuseSlots(DataType* width)
    {
        Function f("reuse");
        auto&    code = block(f, 0).insts;
        for (int i = 0; i < 256; ++i)
        {
            Register a = getVReg(width), b = getVReg(width), c = getVReg(width);
            for (auto r : {a, b, c}) code.push_back(new Instr(Op::MOVZ, {reg(r), new ImmeOperand(i)}));
            code.push_back(new Instr(Op::MADD, {reg(getVReg(width)), reg(a), reg(b), reg(c)}));
        }
        RA::LinearScanRA().allocateFunction(f, Pool(0));
        ASSERT(f.frameInfo.calculateOffsets() == 4 * width->getDataWidth());
    }

    void transferAcrossCall()
    {
        Function f("transfer");
        auto&    code  = block(f, 0).insts;
        auto     input = getVReg(I64);
        code.push_back(new Instr(Op::MOV, {reg(input), reg(PR::x0)}));
        code.push_back(new Instr(Op::BL, {new SymbolOperand("sink")}));
        code.push_back(new Instr(Op::MOV, {reg(PR::x0), reg(input)}));
        auto* ret   = new Instr(Op::RET);
        ret->result = I64;
        code.push_back(ret);
        RA::LinearScanRA().allocateFunction(f, Pool(1));
        // The only register is volatile. Saving/restoring x0 directly
        // both preserves the value and removes the need for a scratch copy.
        int  slot     = -1;
        bool restored = false;
        for (auto* inst : code)
        {
            if (auto* store = dynamic_cast<FIStoreInst*>(inst))
            {
                ASSERT(store->src == PR::x0);
                slot = store->frameIndex;
            }
            if (auto* load = dynamic_cast<FILoadInst*>(inst))
                restored = load->dest == PR::x0 && slot >= 0 && load->frameIndex == slot;
        }
        ASSERT(restored);
    }
}  // namespace

int main()
{
    BE::Targeting::AArch64::InstrAdapter adapter;
    BE::Targeting::setTargetInstrAdapter(&adapter);
    lifetimeHole();
    reuseSlots(BE::I32);
    reuseSlots(BE::I64);
    transferAcrossCall();
    for (unsigned seed = 0; seed < 128; ++seed)
    {
        replay(seed, Pool(seed % 5));
        replay(seed, BE::Targeting::AArch64::RegInfo());
    }
    BE::Targeting::setTargetInstrAdapter(nullptr);
}
