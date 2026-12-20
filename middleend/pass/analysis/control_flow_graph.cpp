#include <middleend/pass/analysis/control_flow_graph.h>
#include <middleend/pass/instruction_operands.h>

namespace ME::Analysis
{
    namespace
    {
        // 深度优先搜索（depth-first search）走到一条路的尽头才回头。
        // 每个栈帧像一张书签：记住自己在哪个块、回来时要继续看第几个后继。
        // 用显式栈，长达数万个块的程序也只占用一层函数调用。
        struct SearchFrame
        {
            size_t blockNumber;
            size_t nextSuccessor;
        };

        // “遇到过”有两种情况：回到仍在栈上的祖先就形成了环；指向已经完成
        // 的块可能只是两个 if 分支在这里会合。把三种状态分开就能在建图时判断有无环。
        enum class VisitState
        {
            Unseen,
            OnStack,
            Finished
        };

        void visitReachableBlocks(ControlFlowGraph& graph)
        {
            std::vector<VisitState>  states(graph.successors.size(), VisitState::Unseen);
            std::vector<SearchFrame> stack{{0, 0}};
            states[0] = VisitState::OnStack;
            while (!stack.empty())
            {
                SearchFrame&               frame   = stack.back();
                const std::vector<size_t>& targets = graph.successors[frame.blockNumber];
                if (frame.nextSuccessor == targets.size())
                {
                    // 后序（postorder）在退出时记录。例如 0 → 1 → 2 → 1 会依次写入 2、1、0。
                    graph.postorder.push_back(frame.blockNumber);
                    states[frame.blockNumber] = VisitState::Finished;
                    stack.pop_back();
                    continue;
                }

                const size_t target = targets[frame.nextSuccessor++];
                // 入栈时就标记。否则上例中 2 会再次进入尚未出栈的 1，永远走不完。
                if (states[target] == VisitState::OnStack) graph.hasReachableCycle = true;
                if (states[target] != VisitState::Unseen) continue;
                states[target] = VisitState::OnStack;
                stack.push_back({target, 0});
            }
        }
    }  // namespace

    void ControlFlowGraph::build(const Function& function)
    {
        // 删块后编号可能有空洞。若只剩块 0 和 5，仍需开 6 个位置才能直接用 5 作下标。
        const size_t capacity = function.blocks.empty() ? 0 : function.blocks.rbegin()->first + 1;
        successors.assign(capacity, {});
        predecessors.assign(capacity, {});
        postorder.clear();
        hasReachableCycle = false;

        // 先忠实记录所有块的边，包括从不可达代码指向可达代码的边。
        // 这里仅分析；真正删除不可达块及其对应的合流输入由后续优化完成。
        for (const std::pair<const size_t, Block*>& entry : function.blocks)
        {
            const size_t source = entry.first;
            for (Instruction* instruction : entry.second->insts)
            {
                if (!instruction->isTerminator()) continue;
                // 终结指令（terminator）把控制权交给另一个块，或者直接返回。
                // 后面即使还写着别的跳转，也不可能执行，故只看第一条终结指令。
                forEachTarget(instruction, [&](Operand* label) -> void {
                    const size_t target = labelNumber(label);
                    if (function.blocks.count(target) == 0) return;
                    // 条件跳转至多有两个目标。真假都到同一块时，只登记一次前驱，
                    // 因为合流指令（Phi）按前驱标签选值，同一个标签只有一项。
                    if (!successors[source].empty() && successors[source].back() == target) return;
                    successors[source].push_back(target);
                    predecessors[target].push_back(source);
                });
                break;
            }
        }
        if (function.blocks.count(0)) visitReachableBlocks(*this);
    }
}  // namespace ME::Analysis
