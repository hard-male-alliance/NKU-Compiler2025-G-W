#include <dominance_analyzer.h>
#include <cstdlib>
#include <iostream>
#include <random>

namespace
{
    using Graph = std::vector<std::vector<int>>;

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
                if (dominator != source && (parent[source] == -1 || dominates[parent[source]][dominator]))
                    parent[source] = dominator;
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
