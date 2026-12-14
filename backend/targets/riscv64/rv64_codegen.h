#ifndef __BACKEND_RV64_RV64_CODEGEN_H__
#define __BACKEND_RV64_RV64_CODEGEN_H__

#include <backend/mir/m_codegen.h>
#include <backend/mir/m_module.h>
#include <backend/targets/riscv64/rv64_defs.h>

namespace BE::RV64
{
    class CodeGen : public BE::MCodeGen
    {
      public:
        using MCodeGen::MCodeGen;
        void generateAssembly() override;

      protected:
        int  instructionBytes(MInstruction* inst) const override;
        void printBranch(MInstruction* inst, int label, bool invert, int64_t distance) override;
        void printInstruction(BE::MInstruction* inst) override;

        void printOperand(const Register& reg) override;
        void printOperand(BE::Operand* op) override;

      private:
        void printJump(int target, int64_t distance);
        void printConditional(const Instr& inst, Operator op, int target, int64_t distance);
        void printOp(MInstruction* inst);
        void printBlockName(int id);
        void printImmediate(const Instr& inst);
        void printOperand(const Label& label);
    };
}  // namespace BE::RV64

#endif  // __BACKEND_RV64_RV64_CODEGEN_H__
