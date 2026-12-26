#include <dominance_analyzer.h>
#include <cstdlib>
#include <iostream>
#include <random>

namespace
{
    using Graph = std::vector<std::vector<int>>;

    // 先读这个小实验，再看 utils/dominance_analyzer.cpp 的快速算法。拿 choose 的图在纸上试：
    //   0 → 1，1 → 2，1 → 3，2 → 3
    // 从 0 涂色，沿每条箭头把能走到的点都涂上。removed 是用手遮住的点，-1 表示整张图都露出来。
    // 遮住 1，只有 0 能涂色；遮住 2，仍能涂到 0、1、3。于是去 3 必经 1，却可以绕过 2。
    std::vector<bool> reachable(const Graph& graph, std::vector<int> pending, int removed)
    {
        std::vector<bool> visited(graph.size());
        while (!pending.empty())
        {
            int target = pending.back();
            pending.pop_back();
            if (target == removed || visited[target]) continue;
            visited[target] = true;
            pending.insert(pending.end(), graph[target].begin(), graph[target].end());
        }
        return visited;
    }

    // Independent oracle: removing a dominator makes its entire subtree unreachable.
    void check(DominanceAnalyzer& result, const Graph& input, const std::vector<int>& roots, bool reverse)
    {
        result.solve(input, roots, reverse);
        const int vertexCount = static_cast<int>(input.size());
        Graph     graph(vertexCount);
        for (int source = 0; source < vertexCount; ++source)
            for (int target : input[source]) graph[reverse ? target : source].push_back(reverse ? source : target);

        // 每次只遮一个点。dominates[A][B] 为真，表示 B 原本能到，遮住 A 后才到不了。
        // 对角线也有含义：遮住一个可达点，它自己就到不了，这正是“自己支配自己”。
        const std::vector<bool>        originallyReachable = reachable(graph, roots, -1);
        std::vector<std::vector<bool>> dominates(vertexCount, std::vector<bool>(vertexCount));
        for (int dominator = 0; dominator < vertexCount; ++dominator)
        {
            const std::vector<bool> remaining = reachable(graph, roots, dominator);
            for (int target = 0; target < vertexCount; ++target)
                dominates[dominator][target] = originallyReachable[target] && !remaining[target];
        }

        Graph                      tree(vertexCount);
        std::vector<int>           parent(vertexCount, -1);
        std::vector<std::set<int>> frontier(vertexCount);
        for (int source = 0; source < vertexCount; ++source)
        {
            for (int dominator = 0; dominator < vertexCount; ++dominator)
            {
                if (!dominates[dominator][source]) continue;
                // 在必经点中选离 source 最近的那个。以 3 为例，先找到 0，再找到 1，
                // 0 支配 1，说明 1 更靠近 3。排除 3 自己后，最后留下的父节点就是 1。
                if (dominator != source && (parent[source] == -1 || dominates[parent[source]][dominator]))
                    parent[source] = dominator;
                // 直接照支配边界（dominance frontier）的定义查：前驱 source 受它支配，
                // 走一步到 target 时，它却没有严格支配 target。等于 target 的情况包含回边。
                for (int target : graph[source])
                    if (dominator == target || !dominates[dominator][target]) frontier[dominator].insert(target);
            }
            if (parent[source] != -1) tree[parent[source]].push_back(source);
        }
        if (result.immediateDominators == parent && result.dominatorTree == tree &&
            result.dominanceFrontier == frontier)
            return;

        std::cerr << "Dominance mismatch: vertices=" << vertexCount << " reverse=" << reverse << " roots:";
        for (int root : roots) std::cerr << ' ' << root;
        std::cerr << "\nedges:";
        for (int source = 0; source < vertexCount; ++source)
            for (int target : input[source]) std::cerr << ' ' << source << "->" << target;
        std::cerr << '\n';
        std::exit(EXIT_FAILURE);
    }

    void checkDeepCycle(DominanceAnalyzer& result)
    {
        // 0 → 1 → ... → 99999 → 0。每个非入口点的前一点都是必经点；最后一条边回到根，
        // 每个点都支配这条边的起点，却都没有严格支配 0。因此所有边界都恰好为 {0}。
        // 这张大图能直接写出答案，省去上面逐点遮挡的开销，也能检验显式栈如何处理深链。
        constexpr int vertexCount = 100000;
        Graph         graph(vertexCount);
        for (int index = 0; index < vertexCount; ++index) graph[index].push_back((index + 1) % vertexCount);
        result.solve(graph, {0});
        for (int target = 0; target < vertexCount; ++target)
        {
            const std::set<int>& frontier = result.dominanceFrontier[target];
            if (result.immediateDominators[target] == target - 1 && frontier.size() == 1 && frontier.count(0)) continue;
            std::cerr << "Deep cycle mismatch at vertex " << target << '\n';
            std::exit(EXIT_FAILURE);
        }
    }
}  // namespace

int main()
{
    DominanceAnalyzer result;
    // All directed graphs on three vertices, including self-loops and every root set.
    // 3 个起点乘 3 个终点有 9 个可能的箭头，用 9 个二进制位表示有或无，共 2^9 = 512 张图。
    // 例如第 5 位（从 0 数起）代表 5/3 → 5%3，即 1 → 2。另用 3 位选择哪些点可以作为起点。
    for (int mask = 0; mask < 512; ++mask)
    {
        Graph graph(3);
        for (int index = 0; index < 9; ++index)
            if ((mask >> index) & 1) graph[index / 3].push_back(index % 3);
        for (int bits = 0; bits < 8; ++bits)
        {
            std::vector<int> roots;
            for (int index = 0; index < 3; ++index)
                if ((bits >> index) & 1) roots.push_back(index);
            check(result, graph, roots, false);
            check(result, graph, roots, true);
        }
    }
    std::mt19937 randomGenerator(1979);
    for (int index = 0; index < 500; ++index)
    {
        int              vertexCount = 1 + randomGenerator() % 30;
        Graph            graph(vertexCount);
        std::vector<int> roots{static_cast<int>(randomGenerator() % vertexCount)};
        for (int edge = 0; edge < vertexCount * (index % 7); ++edge)
            graph[randomGenerator() % vertexCount].push_back(randomGenerator() % vertexCount);
        for (int target = 0; target < vertexCount; ++target)
            if (randomGenerator() % 12 == 0) roots.push_back(target);
        check(result, graph, roots, false);
        check(result, graph, roots, true);
    }
    checkDeepCycle(result);
    check(result, {}, {}, false);
}
