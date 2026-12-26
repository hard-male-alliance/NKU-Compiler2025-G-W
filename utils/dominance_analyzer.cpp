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
    // 阅读顺序：从文件末尾 solve 看输入和输出，先画图猜答案，再跟进两个函数算答案。
    //   numberReachableVertices：① 搜索时给每个可达点编号，记住沿哪些边第一次发现它们。
    //   findDominators：② 逆序给每个点找一个候选，检查哪些候选需要修正；③ 正序填入最终答案。
    //   回到 solve：④ 用这些答案生成支配树和支配边界。这一步是为优化器准备的。
    //
    // 贯穿下面四步的例子：graph = {{1, 2}, {3}, {3}, {4}, {}}，roots = {0}。
    //   0 → 1 → 3 → 4
    //   └→ 2 ──↗
    // 先走左路时，搜索树上 3 的父节点是 1；实际却还可以从 2 进入 3。
    // 所以“搜索时从哪里来”只是线索，“从哪里必经”才是答案。3 的直接支配者是 0。
    // 验算：immediateDominators = [-1, 0, 0, 0, 3]；只有 1 和 2 的支配边界非空，都是 {3}。
    struct Vertex
    {
        int              searchParent       = -1;  // 搜索树的父节点，固定不变。
        int              semiDominatorRank  = -1;  // 唯一存放访问序号的字段；其余链接都用原顶点编号。
        int              linkedAncestor     = -1;  // 已处理部分向上的捷径，压缩路径时会改写。
        int              bestVertex         = -1;  // 这段捷径所代表的路径上，半支配者序号最小的顶点。
        int              immediateDominator = -1;  // 第二步可暂存另一个答案相同的点，第三步才定稿。
        std::vector<int> predecessors;             // 所有从可达点指向这里的边的起点。
        std::vector<int> waitingForDominator;      // 哪些点选了我作候选，正在等判断。
    };

    // 第一步：按深度优先搜索（depth-first search）第一次到达的先后编号。
    // 把顶点编号看成学号，把访问序号看成签到顺序。例中 R 表示虚拟根（编号 5）：
    //   访问序号 rank              0  1  2  3  4  5
    //   顶点编号 order[rank]       R  0  1  3  4  2
    //   搜索树父节点 searchParent  -  R  0  1  3  0
    // 所以 order[5] 是 2。反查时，此刻 vertices[2].semiDominatorRank 存的是 5；
    // 第二步会把这一格改成候选的序号。order 始终不变，供两个方向的遍历使用。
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

    // 初读先看 findDominators 里的候选定义。这里回答它反复提出的问题：
    // 从 start 沿已处理好的搜索树父边向上走，哪个点记下的候选序号最小？
    // 这个点叫 bestVertex。返回它的顶点编号，调用方再查它的 semiDominatorRank。
    // 最上面尚未链接的点只充当终点，排除在比较之外。若 start 自己还未链接，就返回自己。
    int findBestVertex(int start, std::vector<Vertex>& vertices, std::vector<int>& path)
    {
        // 例如父链是 C → B → A，A 还未链接。只有 C 能跳过一个点，所以 path 中只放 C。
        // 一旦发现上面只剩终点（父节点的 linkedAncestor 为 -1），就结束收集。
        for (int current = start; vertices[current].linkedAncestor != -1; current = vertices[current].linkedAncestor)
        {
            if (vertices[vertices[current].linkedAncestor].linkedAncestor == -1) break;
            path.push_back(current);
        }
        // 从上向下拼接，先让上半段算好，再让下半段使用它。例中把 C 直接连到 A，
        // 同时让 C 记住原先 C、B 两段里较好的答案，下一次查询就能跳过 B。
        // 这叫路径压缩（path compression）；压缩的是查询捷径，原始 searchParent 仍完整保留。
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
        // 第二步：候选叫半支配者（semidominator）。直接支配者关心“所有路的必经点”；
        // 这里先问一个容易算的问题：“有没有一条路到当前点，沿途中间点都比当前点更晚被发现？”
        // 起点、终点不算中间点，所以一条直达边总合格。选所有合格起点中访问序号最小的那个。
        // 例如 0 → 2 → 3 的中间点 2 比 3 晚访问，所以 3 的半支配者可以追溯到 0。
        // 半支配者在搜索树上是当前点的祖先，直接支配者要么就是它，要么还要往上找。
        //
        // 逆序处理顶点 2、4、3、1、0，保证处理每个点时，所有晚于它发现的点已选好候选。
        // 序号 0 是虚拟根，作为搜索的共同起点，它本身无需找父节点。
        std::vector<int> path;
        for (size_t rank = order.size() - 1; rank > 0; --rank)
        {
            const int current = order[rank];
            Vertex&   vertex  = vertices[current];
            for (int predecessor : vertex.predecessors)
            {
                // 按最后一条边分类（论文定理 4）。处理 3 时，有两个前驱：
                //   1 比 3 早发现，还没链接。查 1 得到它自己，读到原序号 2，即直达边 1 → 3。
                //   2 比 3 晚发现，已经链接。查 2 得到它自己，读到半支配者 0 的序号 1。
                //   较小的是 1，order[1] = 0，所以 3 选 0。自环若出现，相当于和当前值比，结果不变。
                // 一般地，晚发现的前驱上方也可能有更好的候选；findBestVertex 会比较已链接的整段。
                const int best           = findBestVertex(predecessor, vertices, path);
                vertex.semiDominatorRank = std::min(vertex.semiDominatorRank, vertices[best].semiDominatorRank);
            }

            // 为什么要等？给开头的图多加一条 1 → 2，令 graph[1] = {2, 3}，先走 0 → 1 → 2 → 3。
            // 此时 3 的半支配者是 1：直接边 1 → 3 合格，0 → 2 → 3 却因 2 先于 3
            // 被访问而失去资格。但这条路依然能绕开 1，所以直接支配者仍是 0。
            // 接着按逆序跟两轮循环。这里要区分两张名单：登记看半支配者，取出看搜索树父节点。
            //   current = 3：登记到 1 的名单，链接 3 → 2；查看 2 的名单，3 继续等。
            //   current = 2：登记到 0 的名单，链接 2 → 1；查看 1 的名单，此时轮到 3。
            // 这时从 3 到候选 1 的父链已接通，能一次查完沿途所有可能推翻候选的点。
            vertices[order[vertex.semiDominatorRank]].waitingForDominator.push_back(current);
            vertex.linkedAncestor     = vertex.searchParent;
            std::vector<int>& waiting = vertices[vertex.searchParent].waitingForDominator;
            for (int pending : waiting)
            {
                // 论文推论 1：沿途最小的半支配者序号若和 pending 的一样，名单主人就是答案。
                // 若更小，则 pending 和 best 有相同的直接支配者。上例在 3、2 中选中 2，
                // 因为 2 的半支配者 0 早于 3 的半支配者 1。先记 2，含义是“稍后抄 2 的答案”。
                const int best = findBestVertex(pending, vertices, path);
                vertices[pending].immediateDominator =
                    vertices[best].semiDominatorRank < vertices[pending].semiDominatorRank ? best : vertex.searchParent;
            }
            waiting.clear();
        }

        // 第三步：正序回填。等于半支配者时答案已定；其余格子存的是更早发现的祖先，
        // 轮到自己时，祖先的最终答案已可直接使用。加边的例子中，3 那格从 2 改成 2 的答案 0。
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
    // 结果只给真实顶点留位置。不可达点保持 -1；父节点是虚拟根时也对外显示 -1，
    // 但这个点是可达的，仍要处理它的入边（例如指回入口的边）。
    for (int target = 0; target < virtualRoot; ++target)
    {
        const int parent = vertices[target].immediateDominator;
        if (parent == -1) continue;
        if (parent != virtualRoot)
        {
            immediateDominators[target] = parent;
            dominatorTree[parent].push_back(target);
        }

        // 对每条边 P → T，谁的边界里该有 T？从 P 沿支配树向上，恰好列出所有支配 P 的点。
        // 其中从 T 的直接支配者开始再往上，都严格支配 T，所以要在它之前停下。
        // 回到最初的图。对边 1 → 3，从 1 沿支配树向上走，到 3 的直接支配者 0 之前停止。
        // 因此 3 在 1 的边界里；同理也在 2 的边界里。0 已严格支配 3，故 0 不计入。
        // 换成 0 → 1 → 2 → 1。沿回边 2 → 1 从 2 上行，依次给 2、1 的边界加上 1，再停在 0。
        // 循环头 1 因此在自己的边界里：第一次从 0 来，以后从 2 来，变量可能需要合流。
        // set::insert 返回值的 .second 表示是否新插入。若重复，之前已处理过同一条父链的剩余部分。
        for (int predecessor : vertices[target].predecessors)
        {
            int ancestor = predecessor;
            while (ancestor != parent && dominanceFrontier[ancestor].insert(target).second)
                ancestor = vertices[ancestor].immediateDominator;
        }
    }
}
