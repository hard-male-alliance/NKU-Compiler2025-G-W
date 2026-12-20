#include <middleend/pass/analysis/dominance_information.h>

namespace ME::Analysis
{
    void DominanceInformation::build(const ControlFlowGraph& graph)
    {
        // 支配算法用有符号编号，以便用 -1 表示没有父节点。转换时保留每一个空位，
        // 因此分析结果仍能直接用函数的原始块编号查询。
        std::vector<std::vector<int>> edges;
        edges.reserve(graph.successors.size());
        for (const std::vector<size_t>& targets : graph.successors) edges.emplace_back(targets.begin(), targets.end());

        std::vector<int> stack;
        if (!graph.postorder.empty()) stack.push_back(0);
        analyzer.solve(edges, stack);

        // 树上“谁是谁的祖先”就是图中“谁支配谁”。若每查一次都沿父节点往上爬，
        // 深链会很慢。给支配树按进入顺序编号，则一个节点的整棵子树恰占一段连续区间：
        // 遍历完它所有的孩子，才轮到它的兄弟。例如左子树占 [2,4]，右子树从 5 开始。
        const std::vector<std::vector<int>>& tree = getDominatorTree();
        firstVisit.assign(tree.size(), 0);
        lastVisitInSubtree.assign(tree.size(), 0);
        size_t visitNumber = 0;
        while (!stack.empty())
        {
            const int block = stack.back();
            if (firstVisit[block] != 0)
            {
                // 第二次看到它时，孩子们已全部出栈，当前计数就是区间右端点。
                lastVisitInSubtree[block] = visitNumber;
                stack.pop_back();
                continue;
            }
            firstVisit[block] = ++visitNumber;
            for (int child : tree[block]) stack.push_back(child);
        }
    }

    bool DominanceInformation::dominates(size_t candidate, size_t block) const
    {
        // 访问序号从 1 起，0 留给不可达块。区间包含左端点，因为每个可达块都支配自身。
        return candidate < firstVisit.size() && block < firstVisit.size() && firstVisit[candidate] != 0 &&
               firstVisit[candidate] <= firstVisit[block] && firstVisit[block] <= lastVisitInSubtree[candidate];
    }
}  // namespace ME::Analysis
