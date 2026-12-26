#include <middleend/pass/analysis/control_flow_graph.h>
#include <middleend/pass/instruction_operands.h>

namespace ME::Analysis
{
    namespace
    {
        // 初读从下方 build 开始：先把所有跳转译成表，再回来读这段“从入口沿表找路”。
        // 深度优先搜索（depth-first search，DFS）走到一条路的尽头才回头。
        // 每个栈帧像一张书签：记住自己在哪个块、回来时要继续看第几个后继。
        // 栈（stack）后放先拿，stack.back() 就是当前正在看的那张书签。
        // 用显式栈，长达数万个块的程序也只占用一层函数调用。
        struct SearchFrame
        {
            size_t blockNumber;
            size_t nextSuccessor;
        };

        // “遇到过”有两种情况：回到栈上的自己或祖先就形成了环；指向已经完成
        // 的块可能只是两个 if 分支在这里会合。把三种状态分开就能在建图时判断有无环。
        // 每个可达块只会走一遍 Unseen → OnStack → Finished；不可达块始终是 Unseen。
        enum class VisitState
        {
            Unseen,
            OnStack,
            Finished
        };

        void visitReachableBlocks(ControlFlowGraph& graph)
        {
            // 可达（reachable）只问从块 0 沿箭头能否走到。以头文件中的 choose 为例：
            //   栈内块号（右边是栈顶）    已完成的块 postorder     下一步
            //   [0]                       []                       从入口依次找 1、2、3
            //   [0, 1, 2, 3]              []                       3 返回，没有后继
            //   [0, 1, 2]                 [3]                      2 的唯一后继已搜完
            //   [0, 1]                    [3, 2]                   1 的另一条边也到 3，跳过
            //   [0]                       [3, 2, 1]                0 的所有后继都已搜完
            //   []                        [3, 2, 1, 0]             搜索结束
            // 这张表记录编译器搜图的过程。程序执行 ret 后会离开函数，搜索却要回来查别的路。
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

                // 读出本次目标时就把书签移到下一格。无论是立刻跳过，还是探索完子块才回来，
                // 都从下一条边继续。栈上的 1 再被 2 指到时，只需报告有环，避免重复进入。
                const size_t target = targets[frame.nextSuccessor++];
                if (states[target] == VisitState::OnStack) graph.hasReachableCycle = true;
                if (states[target] != VisitState::Unseen) continue;
                states[target] = VisitState::OnStack;
                stack.push_back({target, 0});
            }
        }
    }  // namespace

    void ControlFlowGraph::build(const Function& function)
    {
        // function.blocks 按块号从小到大存 (块号, 块指针)，rbegin()->first 取最大块号。
        // 删块后编号可能有空洞。若只剩块 0 和 5，仍需开 6 个位置才能直接用 5 作下标。
        const size_t capacity = function.blocks.empty() ? 0 : function.blocks.rbegin()->first + 1;
        successors.assign(capacity, {});
        predecessors.assign(capacity, {});
        postorder.clear();
        hasReachableCycle = false;

        // 先忠实记录所有块的边，包括从不可达代码指向可达代码的边。例如额外有个块 7
        // 直接跳到 3，却没有路从 0 到 7。此时 predecessors[3] 里有 7，postorder 里没有。
        // 真正删除块 7 及其对应的合流输入由 remove_unreachable_code.cpp 完成。
        for (const std::pair<const size_t, Block*>& entry : function.blocks)
        {
            const size_t source = entry.first;
            for (Instruction* instruction : entry.second->insts)
            {
                if (!instruction->isTerminator()) continue;
                // 终结指令（terminator）把控制权交给另一个块，或者直接返回。
                // 后面即使还写着别的跳转，也不可能执行，故只看第一条终结指令。
                // forEachTarget 在 instruction_operands.h：对 br i1 %reg_5, label %Block2, label %Block3
                // 先用标签 2、再用标签 3 调用下面以 [&] 开头的小函数；ret 调用零次。%reg_5 是条件值。
                // 小函数的 return 只结束对当前标签的处理；下方的 break 才结束本块的指令扫描。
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
        // 一个可达的环（cycle）还可能有多个入口。例如 0 可直接去 1 或 2，且 1、2 互相跳转。
        // DFS 能看到环，1 和 2 却都可被绕开。自然循环（natural loop）还要找一个必经的循环头。
        if (function.blocks.count(0)) visitReachableBlocks(*this);
    }
}  // namespace ME::Analysis
