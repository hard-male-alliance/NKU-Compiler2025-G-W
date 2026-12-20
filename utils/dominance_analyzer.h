#ifndef SYSY_DOMINANCE_ANALYZER_H
#define SYSY_DOMINANCE_ANALYZER_H

#include <set>
#include <vector>

class DominanceAnalyzer
{
  public:
    // 直接支配者（immediate dominator）是严格支配当前点的所有点中离它最近的一个。
    // 以它为父节点连边，就得到支配树（dominator tree）。数组下标均为原图顶点编号。
    // 值 -1 表示不可达，或父节点是为了统一处理多个入口而引入的虚拟根。
    std::vector<int>              immediateDominators;
    std::vector<std::vector<int>> dominatorTree;

    // 块 A 的支配边界（dominance frontier）包含这样的块 B：A 支配 B 的至少一个前驱，
    // 但 A 没有严格支配 B。“严格”指排除自己，所以循环头也可能出现在自身的边界里。
    // 例如 if 两条分支会合的地方，来自两边的赋值可能都需要保留。
    std::vector<std::set<int>> dominanceFrontier;

    // 沿反向边分析时，用各个出口作为搜索起点。
    void solve(const std::vector<std::vector<int>>& graph, const std::vector<int>& roots, bool reverse = false);
};

#endif
