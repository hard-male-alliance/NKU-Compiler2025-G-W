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

        // 后序（postorder）是在离开一个块时才登记它。循环头支配循环体：
        // 搜索总是先进入头，访问完它里面的块才离开。所以内层循环头会先登记。
        // 记录每个块的名次，稍后可只给本循环的块排序，省去反复扫描整个函数。
        std::vector<size_t> finishOrder(graph.successors.size());
        for (size_t position = 0; position < graph.postorder.size(); ++position)
            finishOrder[graph.postorder[position]] = position;

        // 每格记下“哪个循环头已经收过这个块”。同一块属于多个嵌套循环时，
        // 外层用自己的头重新盖章，避免每找一个循环就清空整张表。
        std::vector<Block*> collectedBy(graph.successors.size());
        for (size_t headerNumber : graph.postorder)
        {
            // 从入口到 predecessor 必经 header，接着又从 predecessor 跳回 header，
            // 这条边就是回边（back edge）。块号的大小并不能说明谁先执行。
            const std::vector<size_t>& predecessors = graph.predecessors[headerNumber];
            if (std::none_of(predecessors.begin(), predecessors.end(), [&](size_t predecessor) -> bool {
                    return dominance.dominates(headerNumber, predecessor);
                }))
                continue;

            Block*      header = function.blocks.at(headerNumber);
            NaturalLoop loop{header, {}, {}, {header}};
            for (size_t predecessor : predecessors)
            {
                if (!dominance.dominates(0, predecessor)) continue;
                if (dominance.dominates(headerNumber, predecessor))
                    loop.latches.push_back(function.blocks.at(predecessor));
                else
                    loop.entries.push_back(function.blocks.at(predecessor));
            }

            // 从每条回边的起点逆着箭头找前驱。先把循环头标成已收集，
            // 搜索走到那里就停，这样循环外的初始化代码不会被收进来。
            // break 若直接跳往出口，就没有通向回边的路，也会留在集合之外。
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

            // 逆后序（reverse postorder）先看支配者再看被支配者。普通指令的输入
            // 至此都已有定义；循环头 φ 从回边取到的值是例外，两个优化都会单独处理它。
            std::sort(loop.members.begin(), loop.members.end(), [&](const Block* left, const Block* right) -> bool {
                return finishOrder[left->blockId] > finishOrder[right->blockId];
            });
            loops.push_back(std::move(loop));
        }
        return loops;
    }
}  // namespace ME::Analysis
