#include <middleend/pass/optimize.h>
#include <middleend/module/ir_module.h>
#include <middleend/pass/analysis/control_flow_graph.h>
#include <middleend/pass/analysis/memory_effects.h>
#include <middleend/pass/common_subexpression_elimination.h>
#include <middleend/pass/induction_variable_strength_reduction.h>
#include <middleend/pass/loop_invariant_code_motion.h>
#include <middleend/pass/memory_to_register.h>
#include <middleend/pass/remove_unreachable_code.h>
#include <middleend/pass/remove_unused_definitions.h>

namespace ME
{
    void optimize(Module& module, int level)
    {
        // -O0 保留前端的原始结果，方便一行行对照。其余档位走同一组课程优化，
        // 打印 LLVM 中间代码与生成两种目标汇编都从这里取得结果。
        if (level == 0) return;

        std::vector<Function*> functionsWithLoops;
        for (Function* function : module.functions)
        {
            // 先清除走不到的路径，合流时只考虑实际存在的来路。再把局部标量的
            // 读写变成直接传值：例如 x = 3; y = x; 里的第二句可以直接读到 3。
            // 此时一些条件的答案已经写在指令里，再清理一次这些分支及其合流输入。
            RemoveUnreachableCodePass().runOnFunction(*function);
            MemoryToRegisterPass().runOnFunction(*function);
            RemoveUnreachableCodePass().runOnFunction(*function);

            // 公共子表达式删除（Common Subexpression Elimination）复用已算过的值。
            // 先删掉无人使用的计算链，就能避免给一个废弃的乘积创建循环递推变量。
            CommonSubexpressionEliminationPass().runOnFunction(*function);
            RemoveUnusedDefinitionsPass().runOnFunction(*function);

            // 建图时已经顺便看过有没有环。直线程序、普通 if/else 到这里就完成了，
            // 只有包含循环的函数才会产生需要第二次清理的初值、步长和入口判断。
            if (Analysis::analysisManager.get<Analysis::ControlFlowGraph>(*function)->hasReachableCycle)
                functionsWithLoops.push_back(function);
        }

        // 循环里的调用可能转到一个只含直线代码的函数。只要有一个循环，就先根据
        // 所有函数提升后的样子计算调用摘要，再对含循环的函数做外提。
        if (!functionsWithLoops.empty())
        {
            const Analysis::MemoryEffects memoryEffects(module);
            LoopInvariantCodeMotionPass   motion(memoryEffects);
            for (Function* function : functionsWithLoops) motion.runOnFunction(*function);
        }

        for (Function* function : functionsWithLoops)
        {
            // 例如循环中有 i * table[0]。先把稳定的读取移出去，乘法就有了固定系数，
            // 可以改成每轮加一次。新生成的初值、步长也可能与已有算式相同。
            InductionVariableStrengthReductionPass().runOnFunction(*function);
            CommonSubexpressionEliminationPass().runOnFunction(*function);
            RemoveUnusedDefinitionsPass().runOnFunction(*function);
        }
        for (Function* function : module.functions) Analysis::analysisManager.invalidate(*function);
    }
}  // namespace ME
