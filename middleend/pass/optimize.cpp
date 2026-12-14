#include <middleend/pass/optimize.h>
#include <middleend/module/ir_module.h>
#include <middleend/pass/analysis/analysis_manager.h>
#include <middleend/pass/cse.h>
#include <middleend/pass/dce.h>
#include <middleend/pass/inline.h>
#include <middleend/pass/licm.h>
#include <middleend/pass/mem2reg.h>
#include <middleend/pass/reassociate.h>
#include <middleend/pass/sccp.h>
#include <middleend/pass/simplify_cfg.h>
#include <middleend/pass/unify_return.h>

namespace ME
{
    void optimize(Module& module, int level)
    {
        if (level == 0) return;

        // Promote the callee's frame before cloning a call inside a loop.
        for (auto* f : module.functions)
        {
            SimplifyCFGPass().runOnFunction(*f);
            Mem2RegPass().runOnFunction(*f);
        }
        if (level >= 2) InlinePass().runOnModule(module);

        for (auto* f : module.functions)
        {
            CSEPass().runOnFunction(*f);
            SCCPPass().runOnFunction(*f);
            // Create the exit PHI once, after sparse propagation. Otherwise
            // every newly feasible return can rescan all preceding returns.
            UnifyReturnPass().runOnFunction(*f);
            SimplifyCFGPass().runOnFunction(*f);
            DeadCodePass().runOnFunction(*f);

            // Hoisting can expose common expressions across previously
            // disjoint branches, as well as dead guards and PHI inputs.
            LICMPass().runOnFunction(*f);
            ReassociatePass().runOnFunction(*f);
            CSEPass().runOnFunction(*f);
            if (level >= 3) SCCPPass().runOnFunction(*f);
            SimplifyCFGPass().runOnFunction(*f);
            DeadCodePass().runOnFunction(*f);
            Analysis::AM.invalidate(*f);
        }
    }
}  // namespace ME
