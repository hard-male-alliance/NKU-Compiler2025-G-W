#include <dominance_analyzer.h>
#include <algorithm>
#include <cstddef>

namespace
{
    using Graph = std::vector<std::vector<int>>;

    Graph reverseEdges(const Graph& graph)
    {
        Graph reversed(graph.size());
        for (size_t source = 0; source < graph.size(); ++source)
            for (int target : graph[source]) reversed[target].push_back(static_cast<int>(source));
        return reversed;
    }

    // Lengauer & Tarjan, "A Fast Algorithm for Finding Dominators in a Flowgraph" (1979).
    // https://www.cs.princeton.edu/courses/archive/fall03/cs528/handouts/a%20fast%20algorithm%20for%20finding.pdf
    //
    // 贯穿下面四步的例子：入口 0 分别到 1 和 2，二者都到 3，最后 3 到 4。
    //   0 → 1 → 3 → 4
    //   └→ 2 ──↗
    // 先走左路时，搜索树上 3 的父节点是 1；实际却还可以从 2 进入 3。
    // 所以“搜索时从哪里来”只是线索，“从哪里必经”才是答案。3 的直接支配者是 0。
    struct Vertex
    {
        int              searchParent       = -1;  // 搜索树的父节点，固定不变。
        int              semiDominatorRank  = -1;  // 唯一存放访问序号的字段；其余链接都用原顶点编号。
        int              linkedAncestor     = -1;  // 已处理部分向上的捷径，压缩路径时会改写。
        int              bestVertex         = -1;  // 这段捷径所代表的路径上，半支配者序号最小的顶点。
        int              immediateDominator = -1;
        std::vector<int> predecessors;
        std::vector<int> waitingForDominator;
    };

    // 第一步：按深度优先搜索（depth-first search）第一次到达的先后编号。
    // 例中访问顺序为 [虚拟根, 0, 1, 3, 4, 2]。因此 order[5] 为顶点 2，而不是 5。
    std::vector<int> numberReachableVertices(
        const Graph& graph, const std::vector<int>& roots, std::vector<Vertex>& vertices)
    {
        const int           virtualRoot = static_cast<int>(graph.size());
        std::vector<int>    order{virtualRoot};
        std::vector<size_t> nextEdge(vertices.size());
        vertices[virtualRoot].semiDominatorRank = 0;
        vertices[virtualRoot].bestVertex        = virtualRoot;

        // 虚拟根（virtual root）连向所有入口，让多个起点也形成一棵搜索树。
        // 每个点记住下一条待走的边，走完后沿父指针退回，相当于把递归改写为循环。
        int current = virtualRoot;
        while (current != -1)
        {
            const std::vector<int>& targets = current == virtualRoot ? roots : graph[current];
            if (nextEdge[current] == targets.size())
            {
                current = vertices[current].searchParent;
                continue;
            }

            const int target = targets[nextEdge[current]++];
            Vertex&   child  = vertices[target];
            // 即便 3 已从 1 访问过，也要记住 2 → 3 这条边，它正是绕开 1 的证据。
            // 同时只有从入口可达的点会执行这里，不可达的前驱不会影响支配关系。
            child.predecessors.push_back(current);
            if (child.semiDominatorRank != -1) continue;
            child.searchParent      = current;
            child.bestVertex        = target;
            child.semiDominatorRank = static_cast<int>(order.size());
            order.push_back(target);
            current = target;
        }
        return order;
    }

    // 第二步需要反复问：从某个点向上走，已经处理好的路径中，谁的半支配者最早？
    // 利用路径压缩（path compression），沿途把几段路合成一段，并记住其中的最佳答案。
    // 路径最顶端尚未链接的点不参与比较。若起点自己还未链接，就直接返回起点。
    int findBestVertex(int start, std::vector<Vertex>& vertices, std::vector<int>& path)
    {
        for (int current = start; vertices[current].linkedAncestor != -1; current = vertices[current].linkedAncestor)
        {
            if (vertices[vertices[current].linkedAncestor].linkedAncestor == -1) break;
            path.push_back(current);
        }
        // 从上向下更新，保证拼接时上半段已经算好。返回的是“最佳顶点”，不是它的序号。
        while (!path.empty())
        {
            Vertex&       vertex   = vertices[path.back()];
            const Vertex& ancestor = vertices[vertex.linkedAncestor];
            if (vertices[ancestor.bestVertex].semiDominatorRank < vertices[vertex.bestVertex].semiDominatorRank)
                vertex.bestVertex = ancestor.bestVertex;
            vertex.linkedAncestor = ancestor.linkedAncestor;
            path.pop_back();
        }
        return vertices[start].bestVertex;
    }

    void findDominators(const std::vector<int>& order, std::vector<Vertex>& vertices)
    {
        // 第二步：半支配者（semidominator）是一个中间答案。考察所有到达当前点的路径，
        // 要求每个中间点的访问序号都比当前点大，选起点序号最小的那条路径。
        // 例如 0 → 2 → 3 的中间点 2 比 3 晚访问，所以 3 的半支配者可以追溯到 0。
        // 逆序处理正是为了先算好这些晚访问的点。序号 0 是虚拟根，留作终点。
        std::vector<int> path;
        for (size_t rank = order.size() - 1; rank > 0; --rank)
        {
            const int current = order[rank];
            Vertex&   vertex  = vertices[current];
            for (int predecessor : vertex.predecessors)
            {
                // 较早的前驱本身就是候选；较晚的前驱还可以借助已处理的路径继续往前找。
                const int best           = findBestVertex(predecessor, vertices, path);
                vertex.semiDominatorRank = std::min(vertex.semiDominatorRank, vertices[best].semiDominatorRank);
            }

            // 为什么要等？给开头的图多加一条 1 → 2，改成先走 0 → 1 → 2 → 3。
            // 此时 3 的半支配者是 1：直接边 1 → 3 合格，0 → 2 → 3 却因 2 先于 3
            // 被访问而失去资格。但这条路依然能绕开 1，所以直接支配者仍是 0。
            // 把 3 挂到 1 的等待名单里，等 2 也处理完，再借助 2 的半支配者 0 做判断。
            vertices[order[vertex.semiDominatorRank]].waitingForDominator.push_back(current);
            vertex.linkedAncestor     = vertex.searchParent;
            std::vector<int>& waiting = vertices[vertex.searchParent].waitingForDominator;
            for (int pending : waiting)
            {
                // 若向上途中还有点能追溯到更早的半支配者，说明可能绕开原候选。
                // 根据 Lengauer–Tarjan 定理，此时两点的直接支配者相同；先记下该点。
                // 否则等待名单的主人（即半支配者）就是直接支配者。
                const int best = findBestVertex(pending, vertices, path);
                vertices[pending].immediateDominator =
                    vertices[best].semiDominatorRank < vertices[pending].semiDominatorRank ? best : vertex.searchParent;
            }
            waiting.clear();
        }

        // 第三步：正序回填。临时记录的点一定更早被访问，所以它的最终答案已可直接使用。
        for (size_t rank = 1; rank < order.size(); ++rank)
        {
            Vertex& vertex = vertices[order[rank]];
            if (vertex.immediateDominator != order[vertex.semiDominatorRank])
                vertex.immediateDominator = vertices[vertex.immediateDominator].immediateDominator;
        }
    }
}  // namespace

void DominanceAnalyzer::solve(const Graph& graph, const std::vector<int>& roots, bool reverse)
{
    const int virtualRoot = static_cast<int>(graph.size());
    dominatorTree.assign(graph.size(), {});
    dominanceFrontier.assign(graph.size(), {});
    immediateDominators.assign(graph.size(), -1);
    if (graph.empty() || roots.empty()) return;

    std::vector<Vertex>    vertices(graph.size() + 1);
    const std::vector<int> order = reverse ? numberReachableVertices(reverseEdges(graph), roots, vertices)
                                           : numberReachableVertices(graph, roots, vertices);
    findDominators(order, vertices);

    // 第四步：把父指针变成树，再沿每条入边计算支配边界。
    for (int target = 0; target < virtualRoot; ++target)
    {
        const int parent = vertices[target].immediateDominator;
        if (parent == -1) continue;
        if (parent != virtualRoot)
        {
            immediateDominators[target] = parent;
            dominatorTree[parent].push_back(target);
        }

        // 对边 1 → 3，从 1 沿支配树向上走，到 3 的直接支配者 0 之前停止。
        // 因此 3 在 1 的边界里；同理也在 2 的边界里。0 已严格支配 3，故 0 不计入。
        // 对循环回边，循环头可能属于自身的边界，这正是循环变量需要合流的原因。
        // 若重复插入，说明之前已沿同一条父链处理过剩余部分，可以提前停下。
        for (int predecessor : vertices[target].predecessors)
        {
            int ancestor = predecessor;
            while (ancestor != parent && dominanceFrontier[ancestor].insert(target).second)
                ancestor = vertices[ancestor].immediateDominator;
        }
    }
}
