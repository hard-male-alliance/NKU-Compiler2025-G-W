#include <backend/targets/aarch64/aarch64_target.h>
#include <backend/target/registry.h>
#include <backend/targets/aarch64/isel/aarch64_ir_isel.h>
#include <backend/targets/aarch64/aarch64_reg_info.h>
#include <backend/targets/aarch64/aarch64_instr_adapter.h>
#include <backend/targets/aarch64/aarch64_codegen.h>
#include <backend/ra/linear_scan.h>
#include <backend/targets/aarch64/passes/combine.h>
#include <backend/targets/aarch64/passes/lowering/frame_lowering.h>
#include <backend/targets/aarch64/passes/lowering/stack_lowering.h>

namespace BE::Targeting::AArch64
{
    namespace
    {
        struct AutoRegister
        {
            AutoRegister()
            {
                for (auto* name : {"aarch64", "armv8", "arm64"})
                    TargetRegistry::registerTargetFactory(name, []() { return new AArch64Target(); });
            }
        } s_auto_register;
    }  // namespace

    void AArch64Target::runPipeline(ME::Module* ir, BE::Module* backend, std::ostream* out)
    {
        static const InstrAdapter adapter;
        static const RegInfo      regs;

        BE::AArch64::IRIsel(ir, backend).run();
        BE::AArch64::Passes::Lowering::FrameLoweringPass().runOnModule(*backend);
        BE::AArch64::combine(*backend);
        RA::LinearScanRA(adapter).allocate(*backend, regs);
        BE::AArch64::Passes::Lowering::StackLoweringPass().runOnModule(*backend);
        BE::AArch64::Codegen(backend, *out).generateAssembly();
    }
}  // namespace BE::Targeting::AArch64
