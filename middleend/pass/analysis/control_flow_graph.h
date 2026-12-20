#ifndef SYSY_CONTROL_FLOW_GRAPH_H
#define SYSY_CONTROL_FLOW_GRAPH_H

#include <middleend/pass/analysis/analysis_manager.h>
#include <middleend/module/ir_function.h>
#include <vector>

namespace ME::Analysis
{
    // 控制流图（control flow graph）把基本块看成点，把一次可能的跳转看成有向边。
    // 若块 2 能直接跳到块 5，则 successors[2] 含 5，predecessors[5] 含 2。
    class ControlFlowGraph
    {
      public:
        std::vector<std::vector<size_t>> successors;
        std::vector<std::vector<size_t>> predecessors;
        std::vector<size_t>              postorder;  // 仅包含从入口可达的块，按搜索完成的先后排列。
        bool                             hasReachableCycle = false;

        void build(const Function& function);
    };
}  // namespace ME::Analysis

#endif
