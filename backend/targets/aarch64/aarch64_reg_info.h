#ifndef __BACKEND_TARGETS_AARCH64_AARCH64_REG_INFO_H__
#define __BACKEND_TARGETS_AARCH64_AARCH64_REG_INFO_H__

#include <backend/target/target_reg_info.h>
#include <backend/targets/aarch64/aarch64_defs.h>

namespace BE::Targeting::AArch64
{
    class RegInfo : public TargetRegInfo
    {
      public:
        int spRegId() const override { return BE::AArch64::A64_REGISTER_ID_SP; }
        int raRegId() const override { return 30; }
        int zeroRegId() const override { return BE::AArch64::A64_REGISTER_ID_XZR; }

        const std::vector<int>& intArgRegs() const override
        {
            static const std::vector<int> args{0, 1, 2, 3, 4, 5, 6, 7};
            return args;
        }
        const std::vector<int>& floatArgRegs() const override { return intArgRegs(); }

        const std::vector<int>& calleeSavedIntRegs() const override
        {
            static const std::vector<int> saved{19, 20, 21, 22, 23, 24, 25, 26, 27, 28};
            return saved;
        }
        const std::vector<int>& calleeSavedFloatRegs() const override
        {
            static const std::vector<int> saved{8, 9, 10, 11, 12, 13, 14, 15};
            return saved;
        }

        const std::vector<int>& intScratchRegs() const override
        {
            static const std::vector<int> temps{13, 14, 15};
            return temps;
        }
        const std::vector<int>& floatScratchRegs() const override
        {
            static const std::vector<int> temps{29, 30, 31};
            return temps;
        }

        // Keep IP0/IP1 available for late addressing and linker veneers.
        // x18 belongs to the platform; x29 anchors dynamic frames.
        const std::vector<int>& reservedRegs() const override
        {
            static const std::vector<int> reserved{13, 14, 15, 16, 17, 18, 29, 30, 31, 32};
            return reserved;
        }

        const std::vector<int>& intRegs() const override
        {
            static const std::vector<int> pool{
                8, 9, 10, 11, 12, 0, 1, 2, 3, 4, 5, 6, 7, 19, 20, 21, 22, 23, 24, 25, 26, 27, 28};
            return pool;
        }
        const std::vector<int>& floatRegs() const override
        {
            static const std::vector<int> pool = [] {
                std::vector<int> regs;
                for (int id = 16; id <= 28; ++id) regs.push_back(id);
                for (int id = 0; id <= 15; ++id) regs.push_back(id);
                return regs;
            }();
            return pool;
        }
    };
}  // namespace BE::Targeting::AArch64

#endif  // __BACKEND_TARGETS_AARCH64_AARCH64_REG_INFO_H__
