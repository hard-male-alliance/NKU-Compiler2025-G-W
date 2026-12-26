#ifndef SYSY_DOMINANCE_ANALYZER_H
#define SYSY_DOMINANCE_ANALYZER_H

#include <set>
#include <vector>

// 这里处理的是一张用整数编号的有向图；调用方 dominance_information.cpp 把一个基本块当一个点。
// 给定起点，要找出通往每个可达点的所有路上都必经的点。小图上有个笨办法：
// 暂时遮住 A，原先能到的 B 若变得走不到，A 就支配 B。tests/dominance_test.cpp 用它核对答案。
// 正式算法沿一次深度优先搜索得到的树计算，省去为每个 A 重走一遍整张图。
class DominanceAnalyzer
{
  public:
    // 排除当前点自己，所有必经点中最后经过的一个，就是直接支配者（immediate dominator）。
    // 以它为父节点连边，就得到支配树（dominator tree）。数组下标均为原图顶点编号。
    // immediateDominators[3] = 0 和 dominatorTree[0] 含 3 一一对应，原图中可以没有 0 → 3 这条边。
    // 值 -1 表示不可达，或父节点是为了统一处理多个入口而引入的虚拟根。
    std::vector<int>              immediateDominators;
    std::vector<std::vector<int>> dominatorTree;

    // 块 A 的支配边界（dominance frontier）包含这样的块 B：A 支配 B 的至少一个前驱，
    // 但 A 没有严格支配 B。“严格”指排除自己，所以循环头也可能出现在自身的边界里。
    // 例如 0 → 1、0 → 2，1 和 2 都到 3。来自两边的赋值可能都需要保留：
    // dominanceFrontier[1] 和 dominanceFrontier[2] 均含 3；0 严格支配 3，故其边界里没有 3。
    std::vector<std::set<int>> dominanceFrontier;

    // graph[u] 列出一步能从 u 去的点；roots 列出搜索起点，Lab4 正向分析传 {0}。
    // reverse=true 时把所有箭头反过来再搜索。若要从出口向前追溯，调用方把各出口放进 roots。
    void solve(const std::vector<std::vector<int>>& graph, const std::vector<int>& roots, bool reverse = false);
};

#endif
