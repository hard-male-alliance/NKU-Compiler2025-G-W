#include <dom_analyzer.h>
#include <algorithm>
#include <cstddef>

namespace
{
    using Graph = std::vector<std::vector<int>>;

    Graph transpose(const Graph& graph)
    {
        Graph reversed(graph.size());
        for (size_t u = 0; u < graph.size(); ++u)
            for (int v : graph[u]) reversed[v].push_back(static_cast<int>(u));
        return reversed;
    }

    // Lengauer & Tarjan, "A Fast Algorithm for Finding Dominators in a Flowgraph" (1979).
    // All links are block ids; only semi is a DFS number, used for minimum comparisons.
    struct Vertex
    {
        int              parent   = -1;
        int              semi     = -1;
        int              ancestor = -1;
        int              best     = -1;
        int              idom     = -1;
        std::vector<int> predecessors;
        std::vector<int> bucket;
    };

    std::vector<int> number(const Graph& graph, const std::vector<int>& entries, std::vector<Vertex>& nodes)
    {
        const int           root = static_cast<int>(graph.size());
        std::vector<int>    order{root};
        std::vector<size_t> next(nodes.size());
        nodes[root].semi = 0;
        nodes[root].best = root;

        // DFS parent links double as a return stack. Recording edges here discards
        // unreachable predecessors, even when their target is reachable.
        int u = root;
        while (u != -1)
        {
            const auto& edges = u == root ? entries : graph[u];
            if (next[u] == edges.size())
            {
                u = nodes[u].parent;
                continue;
            }
            int v = edges[next[u]++];
            nodes[v].predecessors.push_back(u);
            if (nodes[v].semi != -1) continue;
            nodes[v].parent = u;
            nodes[v].best   = v;
            nodes[v].semi   = static_cast<int>(order.size());
            order.push_back(v);
            u = v;
        }
        return order;
    }

    int evaluate(int v, std::vector<Vertex>& nodes, std::vector<int>& path)
    {
        // The unlinked root of this path has no final semi yet. Exclude it and
        // propagate the best label down the path while compressing the links.
        for (int u = v; nodes[u].ancestor != -1; u = nodes[u].ancestor)
        {
            if (nodes[nodes[u].ancestor].ancestor == -1) break;
            path.push_back(u);
        }
        while (!path.empty())
        {
            auto&       node = nodes[path.back()];
            const auto& up   = nodes[node.ancestor];
            if (nodes[up.best].semi < nodes[node.best].semi) node.best = up.best;
            node.ancestor = up.ancestor;
            path.pop_back();
        }
        return nodes[v].best;
    }

    void findDominators(const std::vector<int>& order, std::vector<Vertex>& nodes)
    {
        std::vector<int> path;
        for (size_t i = order.size() - 1; i > 0; --i)
        {
            int   v    = order[i];
            auto& node = nodes[v];
            for (int pred : node.predecessors) node.semi = std::min(node.semi, nodes[evaluate(pred, nodes, path)].semi);

            nodes[order[node.semi]].bucket.push_back(v);
            node.ancestor = node.parent;
            auto& pending = nodes[node.parent].bucket;
            for (int w : pending)
            {
                int best      = evaluate(w, nodes, path);
                nodes[w].idom = nodes[best].semi < nodes[w].semi ? best : node.parent;
            }
            pending.clear();
        }
        // A provisional dominator points to an earlier vertex sharing the true idom.
        for (size_t i = 1; i < order.size(); ++i)
        {
            auto& node = nodes[order[i]];
            if (node.idom != order[node.semi]) node.idom = nodes[node.idom].idom;
        }
    }
}  // namespace

DomAnalyzer::DomAnalyzer() = default;

void DomAnalyzer::solve(const Graph& graph, const std::vector<int>& entry_points, bool reverse)
{
    const int root = static_cast<int>(graph.size());
    dom_tree.assign(graph.size(), {});
    dom_frontier.assign(graph.size(), {});
    imm_dom.assign(graph.size(), -1);
    if (graph.empty() || entry_points.empty()) return;

    std::vector<Vertex> nodes(graph.size() + 1);
    auto order = reverse ? number(transpose(graph), entry_points, nodes) : number(graph, entry_points, nodes);
    findDominators(order, nodes);

    for (int v = 0; v < root; ++v)
    {
        int parent = nodes[v].idom;
        if (parent == -1) continue;
        if (parent != root)
        {
            imm_dom[v] = parent;
            dom_tree[parent].push_back(v);
        }
        // Every predecessor contributes the chain up to (but excluding) idom(v).
        // At the first duplicate the entire remaining suffix is already covered.
        for (int u : nodes[v].predecessors)
            while (u != parent && dom_frontier[u].insert(v).second) u = nodes[u].idom;
    }
}

void DomAnalyzer::clear()
{
    dom_tree.clear();
    dom_frontier.clear();
    imm_dom.clear();
}
