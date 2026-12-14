#ifndef __BACKEND_RV64_PASSES_LOWERING_FRAME_LOWERING_H__
#define __BACKEND_RV64_PASSES_LOWERING_FRAME_LOWERING_H__

#include <backend/mir/m_module.h>
#include <backend/targets/riscv64/rv64_defs.h>
#include <deque>

namespace BE::RV64::Passes::Lowering
{
    // Consecutive frame accesses share the high part of a displacement.
    // Before allocation each page base is a fresh virtual register. After
    // allocation the caller supplies a dedicated address scratch register.
    class FrameAddress
    {
        Register base;
        Register scratch;
        Register page;
        int64_t  bias = 0;

      public:
        explicit FrameAddress(const Function& func, Register scratch = {})
            : base(func.hasDynamicStack ? PR::fp : PR::sp), scratch(scratch)
        {}

        void resolve(Instr& inst, std::deque<MInstruction*>& out);
        void invalidate() { bias = 0; }
    };

    class FrameLoweringPass
    {
      public:
        void runOnModule(BE::Module& module);

      private:
        void runOnFunction(BE::Function* func);
    };
}  // namespace BE::RV64::Passes::Lowering

#endif  // __BACKEND_RV64_PASSES_LOWERING_FRAME_LOWERING_H__
