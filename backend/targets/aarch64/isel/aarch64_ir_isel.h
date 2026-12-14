#ifndef SYSY_AARCH64_IR_ISEL_H
#define SYSY_AARCH64_IR_ISEL_H

#include <backend/isel/direct_isel.h>
#include <backend/targets/aarch64/aarch64_defs.h>

namespace BE::Targeting
{
    class BackendTarget;
}

namespace BE::AArch64
{
    class IRIsel final : public DirectISel
    {
      public:
        IRIsel(ME::Module* ir, Module* output, Targeting::BackendTarget* = nullptr)
            : DirectISel(ir, output, ABI::AAPCS64)
        {}

        using DirectISel::visit;
        void visit(ME::ArithmeticInst& inst) override;
        void visit(ME::IcmpInst& inst) override;
        void visit(ME::FcmpInst& inst) override;
        void visit(ME::FP2SIInst& inst) override;
        void visit(ME::SI2FPInst& inst) override;
        void visit(ME::ZextInst& inst) override;

      private:
        void dividePower(Register dst, Register x, int shift);
        void divideReciprocal(Register dst, Register x, int64_t d);
        void divide(Register dst, Register x, int64_t divisor, bool remainder);
        bool immediate(Operator op, Register dst, Register lhs, int64_t rhs);
        Cond compare(ME::IcmpInst& inst);
        Cond compare(ME::FcmpInst& inst);

        void constant(Register dst, int64_t bits) override;
        void global(Register dst, const std::string& name) override;
        void copy(Register dst, Register src) override;
        void access(Operator op, Register data, Address addr);
        void address(Register dst, Address addr) override;
        void load(Register dst, Address addr) override;
        void store(Register src, Address addr) override;
        void indexed(Register dst, Register base, Register index, int64_t scale) override;
        void allocate(Register dst, Register count, int width) override;
        void saveStack(Register dst) override;
        void restoreStack(Register src) override;
        void trap() override;
        void jump(uint32_t label) override;
        void branch(ME::Operand* cond, ME::Instruction* cmp, uint32_t yes, uint32_t no) override;
        void outgoing(Register src, int offset) override;
        void call(const std::string& name, int gprs, int fprs, DataType* result) override;
        void ret(DataType* result) override;
    };
}  // namespace BE::AArch64

#endif
