#ifndef SYSY_CONTROL_FLOW_GRAPH_H
#define SYSY_CONTROL_FLOW_GRAPH_H

#include <middleend/pass/analysis/analysis_manager.h>
#include <middleend/module/ir_function.h>
#include <vector>

namespace ME::Analysis
{
    // 在一份 .ll 文件中，任取一个块标签（如 Block1:），从这里顺着读，直到 br（跳转）或 ret（返回）。
    // 这样一段只有开头能跳入、中途顺序执行的指令叫基本块（basic block）。
    // 把一个函数的基本块画成点，把块末的跳转画成箭头，就是控制流图（control flow graph，CFG）。
    //
    // 读 examples/lab4_basics.sy 的 choose（-O0）：把 BlockK 简写为 K，只抄每块末尾的去向。
    //   块    做什么                后继 successors     前驱 predecessors
    //   0     进入函数              [1]                 []
    //   1     x = 1，判断 flag      [2, 3]              [0]
    //   2     x = 2                 [3]                 [1]
    //   3     读 x 并返回           []                  [1, 2]
    // 同一条边 1 → 3 记两次：顺着箭头问“从 1 能去哪儿”，逆着问“谁能把 x 带到 3”。
    // 运行一次只走真假两路之一；编译时两条边都要记，才能解释两种输入的结果。
    class ControlFlowGraph
    {
      public:
        std::vector<std::vector<size_t>> successors;
        std::vector<std::vector<size_t>> predecessors;
        // 上面两张表按块号查，下面这张表按位置读：在 choose 中 postorder[0] 是最先搜完的块号 3。
        std::vector<size_t>              postorder;  // 仅包含从入口可达的块，按搜索完成的先后排列。
        // optimize.cpp 用这个开关筛出值得分析循环的函数；循环头和成员由 natural_loop.cpp 找。
        bool                             hasReachableCycle = false;

        void build(const Function& function);
    };
}  // namespace ME::Analysis

#endif
