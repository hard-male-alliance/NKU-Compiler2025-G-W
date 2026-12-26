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
    // Lab4 阅读起点（逐行例子：doc/lab4-reading.md）。把优化器和被优化的程序分开看：
    //   这里的 for 遍历函数定义。main 虽然写了 choose(0) 和 choose(1)，两次调用仍共用一份代码。
    //   分析 choose 的函数体时，flag 代表任意传入值，所以两条路都要保留。运行时每次只走一条。
    //
    // 每个以 Pass 结尾的类负责一种改写。跳到它的 .cpp 时，从末尾的 runOnFunction 读起，
    // 再按调用顺序往上找小函数。第一次跟 examples/lab4_basics.sy，只需读第一个 for。
    void optimize(Module& module, int level)
    {
        // -O0 保留前端的原始结果，方便一行行对照。其余档位走同一组课程优化，
        // 打印 LLVM 中间代码与生成两种目标汇编都从这里取得结果。
        if (level == 0) return;

        std::vector<Function*> functionsWithLoops;
        for (Function* function : module.functions)
        {
            // ① 看路：基本块（basic block）是一段顺着执行、到末尾才跳转或返回的指令。
            // 从入口 Block0 出发，清掉走不到的部分。这样下一步在岔路汇合时只考虑真实来路。
            RemoveUnreachableCodePass().runOnFunction(*function);

            // ② 看值：内存提升（memory to register，mem2reg）把合适的局部标量从“读写地址”
            // 改成“直接用值”。straight 里第一次读 x 直接取 4。choose 里则要在 Block3
            // 加一条合流指令（φ，phi）：刚从 Block1 来就取 1，刚从 Block2 来就取 2。
            MemoryToRegisterPass().runOnFunction(*function);

            // ③ 为什么又看路？knownBranch 中 take = 1; if (take) 的条件起初要从内存读。
            // ② 让判断露出原形：1 != 0。现在可以只跳到真分支，把只有一项的 φ 换成那一项。
            RemoveUnreachableCodePass().runOnFunction(*function);

            // ④ 公共子表达式删除（common subexpression elimination，CSE）：
            // 看 examples/optimization.sy 的 sharedProduct。走到任一分支前都算过 left * right，
            // 两边的整数乘法都能复用它。② 已把多次从内存读出的 left 统一成同一个参数名。
            CommonSubexpressionEliminationPass().runOnFunction(*function);

            // ⑤ 看谁还在用：choose 中 discarded 的写入在 ② 消失，(x + 10) * 3 还在。
            // 从结果往前划掉乘法、加法，停在仍被 return 使用的 x。放在循环优化前还有一个好处：
            // 若先把废弃的乘法改成“本轮依赖上一轮”的递推，两个值会互相使用，计数就难以归零。
            RemoveUnusedDefinitionsPass().runOnFunction(*function);

            // 建控制流图（control-flow graph，CFG）时已经顺便查过：从入口走，能绕回原处吗？
            // get<...> 向分析管理器借这张图。先用这个便宜的问题筛选，再在各循环优化内部
            // 用 findNaturalLoops 确认哪些块一起构成一个循环。列表里只存指向现有 Function
            // 对象的指针，后两轮继续改写同一个对象。
            if (Analysis::analysisManager.get<Analysis::ControlFlowGraph>(*function)->hasReachableCycle)
                functionsWithLoops.push_back(function);
        }

        // ⑥ 循环不变量外提（loop-invariant code motion，LICM）。先看整个模块：
        // stableMemory 的循环调用 twiceAt，后者只有直线代码，却决定这次调用读了哪块内存。
        // MemoryEffects 为调用整理读写摘要；motion 再查输入是否稳定、原程序何时会执行它。
        // 两件事分开看：读到的值每轮相同，也要照顾循环执行零次的情况。对照 changingMemory。
        if (!functionsWithLoops.empty())
        {
            const Analysis::MemoryEffects memoryEffects(module);
            LoopInvariantCodeMotionPass   motion(memoryEffects);
            for (Function* function : functionsWithLoops) motion.runOnFunction(*function);
        }

        for (Function* function : functionsWithLoops)
        {
            // ⑦ 强度削弱（strength reduction）：progression 中 i 每次加 2，7*i+1 就每次加 14。
            // 以 22 为初值递推，保留原来的循环判断。若系数来自 table[0]，⑥ 把稳定的读取
            // 移出去后，这一步也有机会认出它是固定系数。
            InductionVariableStrengthReductionPass().runOnFunction(*function);

            // ⑧ 收尾：新生成的初值和步长也可能与已有算式重复。旧算式只改写了末端时，
            // 它的中间结果也可能刚好失去最后一个读者，例如上面的 7*i。这两步和 ④⑤ 共用实现。
            CommonSubexpressionEliminationPass().runOnFunction(*function);
            RemoveUnusedDefinitionsPass().runOnFunction(*function);
        }
        // 交给打印器或后端的是改好的 IR。分析表只在优化期间复用，这里归还所有函数占用的缓存。
        for (Function* function : module.functions) Analysis::analysisManager.invalidate(*function);
    }
}  // namespace ME
