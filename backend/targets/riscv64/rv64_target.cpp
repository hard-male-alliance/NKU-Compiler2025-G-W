#include <backend/targets/riscv64/rv64_target.h>
#include <backend/ra/linear_scan.h>
#include <backend/target/registry.h>
#include <backend/targets/riscv64/isel/rv64_ir_isel.h>
#include <backend/targets/riscv64/passes/lowering/frame_lowering.h>
#include <backend/targets/riscv64/passes/lowering/stack_lowering.h>
#include <backend/targets/riscv64/rv64_codegen.h>
#include <backend/targets/riscv64/rv64_instr_adapter.h>
#include <backend/targets/riscv64/rv64_reg_info.h>

namespace BE::Targeting::RV64
{
    namespace
    {
        struct AutoRegister
        {
            AutoRegister()
            {
                for (auto name : {"riscv64", "riscv", "rv64"})
                    TargetRegistry::registerTargetFactory(name, []() { return new Target(); });
            }
        } s_auto_register;
    }  // namespace

    void Target::runPipeline(ME::Module* ir, BE::Module* backend, std::ostream* out)
    {
        using namespace BE::RV64::Passes::Lowering;
        static const InstrAdapter adapter;
        static const RegInfo      regs;

        BE::RV64::IRIsel(ir, backend).run();
        FrameLoweringPass().runOnModule(*backend);
        RA::LinearScanRA(adapter).allocate(*backend, regs);
        StackLoweringPass().runOnModule(*backend);
        BE::RV64::CodeGen(backend, *out).generateAssembly();
    }
}  // namespace BE::Targeting::RV64
