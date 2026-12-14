#include <dom_analyzer.h>
#include <cstdlib>
#include <iostream>
#include <random>

namespace
{
    using Graph = std::vector<std::vector<int>>;

    std::vector<bool> reachable(const Graph& graph, std::vector<int> work, int removed)
    {
        std::vector<bool> seen(graph.size());
        while (!work.empty())
        {
            int v = work.back();
            work.pop_back();
            if (v == removed || seen[v]) continue;
            seen[v] = true;
            work.insert(work.end(), graph[v].begin(), graph[v].end());
        }
        return seen;
    }

    // Independent oracle: removing a dominator makes its entire subtree unreachable.
    void check(DomAnalyzer& result, const Graph& input, const std::vector<int>& roots, bool reverse)
    {
        result.solve(input, roots, reverse);
        const int n = static_cast<int>(input.size());
        Graph     graph(n);
        for (int u = 0; u < n; ++u)
            for (int v : input[u]) graph[reverse ? v : u].push_back(reverse ? u : v);

        auto                           live = reachable(graph, roots, -1);
        std::vector<std::vector<bool>> dominates(n, std::vector<bool>(n));
        for (int d = 0; d < n; ++d)
        {
            auto without = reachable(graph, roots, d);
            for (int v = 0; v < n; ++v) dominates[d][v] = live[v] && !without[v];
        }

        Graph                      tree(n);
        std::vector<int>           parent(n, -1);
        std::vector<std::set<int>> frontier(n);
        for (int u = 0; u < n; ++u)
        {
            for (int d = 0; d < n; ++d)
            {
                if (!dominates[d][u]) continue;
                if (d != u && (parent[u] == -1 || dominates[parent[u]][d])) parent[u] = d;
                for (int v : graph[u])
                    if (d == v || !dominates[d][v]) frontier[d].insert(v);
            }
            if (parent[u] != -1) tree[parent[u]].push_back(u);
        }
        if (result.imm_dom == parent && result.dom_tree == tree && result.dom_frontier == frontier) return;

        std::cerr << "Dominance mismatch: vertices=" << n << " reverse=" << reverse << " roots:";
        for (int r : roots) std::cerr << ' ' << r;
        std::cerr << "\nedges:";
        for (int u = 0; u < n; ++u)
            for (int v : input[u]) std::cerr << ' ' << u << "->" << v;
        std::cerr << '\n';
        std::exit(EXIT_FAILURE);
    }

    void checkDeepCycle(DomAnalyzer& result)
    {
        constexpr int n = 100000;
        Graph         graph(n);
        for (int i = 0; i < n; ++i) graph[i].push_back((i + 1) % n);
        result.solve(graph, {0});
        for (int v = 0; v < n; ++v)
        {
            const auto& df = result.dom_frontier[v];
            if (result.imm_dom[v] == v - 1 && df.size() == 1 && df.count(0)) continue;
            std::cerr << "Deep cycle mismatch at vertex " << v << '\n';
            std::exit(EXIT_FAILURE);
        }
    }
}  // namespace

int main()
{
    DomAnalyzer result;
    // All directed graphs on three vertices, including self-loops and every root set.
    for (int mask = 0; mask < 512; ++mask)
    {
        Graph graph(3);
        for (int i = 0; i < 9; ++i)
            if ((mask >> i) & 1) graph[i / 3].push_back(i % 3);
        for (int bits = 0; bits < 8; ++bits)
        {
            std::vector<int> roots;
            for (int i = 0; i < 3; ++i)
                if ((bits >> i) & 1) roots.push_back(i);
            check(result, graph, roots, false);
            check(result, graph, roots, true);
        }
    }
    std::mt19937 rng(1979);
    for (int i = 0; i < 500; ++i)
    {
        int              n = 1 + rng() % 30;
        Graph            graph(n);
        std::vector<int> roots{static_cast<int>(rng() % n)};
        for (int edge = 0; edge < n * (i % 7); ++edge) graph[rng() % n].push_back(rng() % n);
        for (int v = 0; v < n; ++v)
            if (rng() % 12 == 0) roots.push_back(v);
        check(result, graph, roots, false);
        check(result, graph, roots, true);
    }
    checkDeepCycle(result);
    check(result, {}, {}, false);
}
