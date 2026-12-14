#ifndef SYSY_AARCH64_CODEGEN_H
#define SYSY_AARCH64_CODEGEN_H

#include <backend/mir/m_codegen.h>
#include <backend/targets/aarch64/aarch64_defs.h>

namespace BE::AArch64
{
    class Codegen final : public MCodeGen
    {
      public:
        using MCodeGen::MCodeGen;
        void generateAssembly() override;

      private:
        int  instructionBytes(MInstruction* inst) const override;
        void printBranch(MInstruction* inst, int label, bool invert, int64_t distance) override;
        void printInstruction(MInstruction* inst) override;
        void printOperand(const Register& reg) override;
        void printOperand(Operand* operand) override;

        std::string label(int id) const;
        void        printCondition(const Instr& branch, bool invert);
        void        printAddress(Register reg, const std::string& symbol);
    };
}  // namespace BE::AArch64

#endif
