#ifndef SYSY_DOMINANCE_INFORMATION_H
#define SYSY_DOMINANCE_INFORMATION_H

#include <middleend/pass/analysis/control_flow_graph.h>
#include <dominance_analyzer.h>

namespace ME::Analysis
{
    // 可达问“有一条路吗”，支配问“每条路都经过它吗”。从入口到可达块 B 的
    // 每条路都经过 A，就说 A 支配（dominate）B；再要求 A != B，叫严格支配（strict dominance）。
    //
    // 接 control_flow_graph.h 中的 choose：从 0 到 3 有两条路 0 → 1 → 3 和 0 → 1 → 2 → 3。
    // 必经点有 0、1、3；去掉 3 自己，最后一个必经点 1 叫 3 的直接支配者（immediate dominator）。
    // 2 虽然是 3 的前驱，却能被绕开。把 2 里算出的值拿到 3 直接用，flag 为零时就会缺值。
    // 反过来，1 支配 3 只保证执行过 x = 1；沿第二条路走，x 还会被改写成 2。
    class DominanceInformation
    {
        DominanceAnalyzer   analyzer;
        std::vector<size_t> firstVisit;
        std::vector<size_t> lastVisitInSubtree;

      public:
        void build(const ControlFlowGraph& graph);
        // 参数是块号，先写“谁必经”，再写“到哪里”。同块内谁先算、谁先用还要看指令顺序。
        bool dominates(size_t candidate, size_t block) const;

        // 对照 choose 手算三张表；初读优化算法时，先用这些答案，求法见 utils/dominance_analyzer.cpp。
        //   支配树（dominator tree）：把直接支配者画成父节点，tree[1] = [2, 3]。
        //   支配边界（dominance frontier）：从 A 支配的地方走一步，能到达哪些 A 未严格支配的块？
        //     2 支配自己，走 2 → 3 后，3 还可从 1 直达，所以 frontier[2] = {3}。
        //     memory_to_register.cpp 在这里考虑为 x 生成合流指令 φ（phi）。通用定义见 dominance_analyzer.h。
        //   直接支配者：树边反过来查，按块号 0、1、2、3 依次得到 [-1, 0, 1, 1]。
        const std::vector<std::vector<int>>& getDominatorTree() const { return analyzer.dominatorTree; }
        const std::vector<std::set<int>>&    getDominanceFrontier() const { return analyzer.dominanceFrontier; }
        const std::vector<int>&              getImmediateDominators() const { return analyzer.immediateDominators; }
    };
}  // namespace ME::Analysis

#endif
