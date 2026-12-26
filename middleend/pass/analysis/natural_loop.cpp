#include <middleend/pass/analysis/natural_loop.h>
#include <middleend/pass/analysis/dominance_information.h>
#include <algorithm>

namespace ME::Analysis
{
    std::vector<NaturalLoop> findNaturalLoops(Function& function)
    {
        const ControlFlowGraph&     graph     = *analysisManager.get<ControlFlowGraph>(function);
        const DominanceInformation& dominance = *analysisManager.get<DominanceInformation>(function);
        std::vector<NaturalLoop>    loops;

        // 对照 natural_loop.h 的图，先找出哪些边能回到循环头，再找出哪些块能走到这些边。
        // 控制流图（control flow graph）给出前驱，支配关系告诉我们哪些块是必经之地。
        // 两者都由分析管理器提供，这里只读图，结果是一份供两个循环优化使用的名单。
        //
        // 后序（postorder）是在搜索完一个块的所有后继、准备退回时才登记它。
        // 循环头支配循环体：搜索总是先进入头，访问完里面的块才离开。内层头因此先登记。
        // 样例建图时先搜索真分支，postorder = [4,3,5,2,1,0]。反查表从 0 开始，最先登记的是 4，
        // 就记 finishOrder[4] = 0。稍后可只给本循环的成员排序，省去反复扫描整个函数。
        std::vector<size_t> finishOrder(graph.successors.size());
        for (size_t position = 0; position < graph.postorder.size(); ++position)
            finishOrder[graph.postorder[position]] = position;

        // 每格记下“哪个循环头已经收过这个块”。同一块属于多个嵌套循环时，
        // 外层用自己的头重新盖章，避免每找一个循环就清空整张表。
        std::vector<Block*> collectedBy(graph.successors.size());
        for (size_t headerNumber : graph.postorder)
        {
            // 设想当前检查的块 H 是循环头。若从函数入口走到某个前驱 P 必经 H
            // （H 支配 P），那么 P → H 就是回边（back edge）：已经走过 H，现在再次到达。
            // none_of 表示“一个符合条件的前驱也找不到”，此时跳过 H。即使图中有环，
            // 若可以从环外分别进入环上不同的块，也可能找不到一个这样的公共循环头。
            const std::vector<size_t>& predecessors = graph.predecessors[headerNumber];
            if (std::none_of(predecessors.begin(), predecessors.end(), [&](size_t predecessor) -> bool {
                    return dominance.dominates(headerNumber, predecessor);
                }))
                continue;

            Block*      header = function.blocks.at(headerNumber);
            NaturalLoop loop{header, {}, {}, {header}};
            // 按头组成一个循环，再把所有可达前驱分成两组。块 2 的前驱是 1 和 4：
            // 从 0 能直接到 1；要到 4 却必须经过 2。故 1 归 entries，4 归 latches。
            // 函数入口 0 支配所有可达块，用它排除从不可达块指进来的边。
            for (size_t predecessor : predecessors)
            {
                if (!dominance.dominates(0, predecessor)) continue;
                if (dominance.dominates(headerNumber, predecessor))
                    loop.latches.push_back(function.blocks.at(predecessor));
                else
                    loop.entries.push_back(function.blocks.at(predecessor));
            }

            // 为什么逆着箭头找？从 2 正着走也能到返回块 5，它却走不到回边。
            // 反过来，若一个块受 2 支配，且能在再次经过 2 前走到 4，它就能参与这一轮。
            // 只负责 break、直接跳往出口的块也会留在集合之外。
            //
            // pending 是待处理的栈，先装入所有回边起点。取出 4 加入成员，压入它的前驱 3；
            // 取出 3 加入成员，压入 2。头 2 在搜索前已收集，到此为止，循环外的 1 就留在外面。
            // 若 H 直接跳回自己，H 同时是头和回边起点，第一次取出它就会命中同一条去重规则。
            collectedBy[headerNumber]   = header;
            std::vector<Block*> pending = loop.latches;
            while (!pending.empty())
            {
                Block* block = pending.back();
                pending.pop_back();
                if (collectedBy[block->blockId] == header) continue;
                collectedBy[block->blockId] = header;
                loop.members.push_back(block);
                for (size_t predecessor : graph.predecessors[block->blockId])
                    if (dominance.dominates(headerNumber, predecessor))
                        pending.push_back(function.blocks.at(predecessor));
            }

            // 注意两种顺序：外面的 for 按后序找各个头，这里把同一循环的成员按名次从大到小排。
            // 样例中收集到 [2,4,3]，名次分别是 [3,0,1]，排好得到 [2,3,4]。
            // 逆后序（reverse postorder）先看支配者再看被支配者，方便沿普通指令的定义找到使用。
            // φ 要单独看：块 2 的 φ 会用到块 4 的更新值，即使扫描时 4 还排在后面。
            std::sort(loop.members.begin(), loop.members.end(), [&](const Block* left, const Block* right) -> bool {
                return finishOrder[left->blockId] > finishOrder[right->blockId];
            });
            loops.push_back(std::move(loop));
        }
        return loops;
    }
}  // namespace ME::Analysis
