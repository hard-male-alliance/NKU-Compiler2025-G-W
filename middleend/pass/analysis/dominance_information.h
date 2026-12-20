#ifndef SYSY_DOMINANCE_INFORMATION_H
#define SYSY_DOMINANCE_INFORMATION_H

#include <middleend/pass/analysis/control_flow_graph.h>
#include <dominance_analyzer.h>

namespace ME::Analysis
{
    // 从入口到块 B 的每一条路都经过块 A，就说 A 支配（dominate）B。
    // 例如 if 的两个分支都要经过判断块，互相却没有这种必经关系。
    class DominanceInformation
    {
        DominanceAnalyzer   analyzer;
        std::vector<size_t> firstVisit;
        std::vector<size_t> lastVisitInSubtree;

      public:
        void build(const ControlFlowGraph& graph);
        bool dominates(size_t candidate, size_t block) const;

        const std::vector<std::vector<int>>& getDominatorTree() const { return analyzer.dominatorTree; }
        const std::vector<std::set<int>>&    getDominanceFrontier() const { return analyzer.dominanceFrontier; }
        const std::vector<int>&              getImmediateDominators() const { return analyzer.immediateDominators; }
    };
}  // namespace ME::Analysis

#endif
