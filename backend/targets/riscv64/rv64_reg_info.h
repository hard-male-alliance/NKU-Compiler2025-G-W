#ifndef __BACKEND_TARGETS_RISCV64_RV64_REG_INFO_H__
#define __BACKEND_TARGETS_RISCV64_RV64_REG_INFO_H__

#include <backend/target/target_reg_info.h>

namespace BE::Targeting::RV64
{
    class RegInfo : public TargetRegInfo
    {
      public:
        int spRegId() const override { return 2; }
        int raRegId() const override { return 1; }
        int zeroRegId() const override { return 0; }

        const std::vector<int>& intArgRegs() const override
        {
            static const std::vector<int> regs{10, 11, 12, 13, 14, 15, 16, 17};
            return regs;
        }
        const std::vector<int>& floatArgRegs() const override
        {
            static const std::vector<int> regs{42, 43, 44, 45, 46, 47, 48, 49};
            return regs;
        }

        const std::vector<int>& calleeSavedIntRegs() const override
        {
            static const std::vector<int> regs{8, 9, 18, 19, 20, 21, 22, 23, 24, 25, 26, 27};
            return regs;
        }
        const std::vector<int>& calleeSavedFloatRegs() const override
        {
            static const std::vector<int> regs{40, 41, 50, 51, 52, 53, 54, 55, 56, 57, 58, 59};
            return regs;
        }

        // Keep t6 available for late stack addressing and long jumps, even
        // when a spill sequence is already using t3-t5.
        const std::vector<int>& reservedRegs() const override
        {
            static const std::vector<int> regs{0, 1, 2, 3, 4, 8, 28, 29, 30, 31, 61, 62, 63};
            return regs;
        }
        const std::vector<int>& intScratchRegs() const override
        {
            static const std::vector<int> regs{28, 29, 30};
            return regs;
        }
        const std::vector<int>& floatScratchRegs() const override
        {
            static const std::vector<int> regs{61, 62, 63};
            return regs;
        }

        const std::vector<int>& intRegs() const override
        {
            static const std::vector<int> regs{
                10, 11, 12, 13, 14, 15, 16, 17, 5, 6, 7, 9, 18, 19, 20, 21, 22, 23, 24, 25, 26, 27};
            return regs;
        }
        const std::vector<int>& floatRegs() const override
        {
            static const std::vector<int> regs{42,
                43,
                44,
                45,
                46,
                47,
                48,
                49,
                32,
                33,
                34,
                35,
                36,
                37,
                38,
                39,
                60,
                40,
                41,
                50,
                51,
                52,
                53,
                54,
                55,
                56,
                57,
                58,
                59};
            return regs;
        }
    };
}  // namespace BE::Targeting::RV64

#endif  // __BACKEND_TARGETS_RISCV64_RV64_REG_INFO_H__
