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

        // 这里先把 stack 当作“入口列表”。有可达块就从 0 开始；solve 只读这个列表，
        // 回来时它仍装着树根，正好用作下面遍历支配树的栈。空函数则两步都自然跳过。
        std::vector<int> stack;
        if (!graph.postorder.empty()) stack.push_back(0);
        analyzer.solve(edges, stack);

        // 在支配树上问“谁是谁的祖先（含自己）”就能回答原图中“谁支配谁”。
        // 若每查一次都沿父节点往上爬，深链会很慢。换个方法：每进入一个节点就发一个新序号。
        // 访问完它和它的所有后代才轮到兄弟，所以整棵子树恰好占一段连续区间。
        //
        // choose 中 tree[1] = [2, 3]。先压入 2 再压入 3，栈顶的 3 先处理。按块号查表：
        //   块号                        0  1  2  3
        //   firstVisit（进入时发号）    1  2  4  3
        //   lastVisitInSubtree（末号）  4  4  4  3
        // 这次给支配树发号，和建控制流图时的搜索顺序是两回事。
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
            // 先把自己留在栈里当“结束标记”，孩子都弹出后，自己才会再次成为栈顶。
            firstVisit[block] = ++visitNumber;
            for (int child : tree[block]) stack.push_back(child);
        }
    }

    bool DominanceInformation::dominates(size_t candidate, size_t block) const
    {
        // 访问序号从 1 起，0 留给不可达块。区间包含左端点，因为每个可达块都支配自身。
        // dominates(1, 3) 看 3 的序号 3 是否落在 [2, 4] 中；dominates(2, 3) 看的是 [4, 4]。
        // 两次都只需查表比较。不可达块的序号 0 落在所有有效区间之外。
        return candidate < firstVisit.size() && block < firstVisit.size() && firstVisit[candidate] != 0 &&
               firstVisit[candidate] <= firstVisit[block] && firstVisit[block] <= lastVisitInSubtree[candidate];
    }
}  // namespace ME::Analysis
