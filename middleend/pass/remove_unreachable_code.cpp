#include <middleend/pass/remove_unreachable_code.h>
#include <middleend/pass/analysis/control_flow_graph.h>
#include <middleend/pass/instruction_operands.h>
#include <algorithm>
#include <unordered_map>

namespace ME
{
    namespace
    {
        void removeAfterTerminator(Block& block)
        {
            // 基本块（basic block）里按顺序执行，第一条终结指令（terminator）就会让程序
            // 跳走或返回。例如“return 1; putint(2);”中，保留返回指令，删掉后面的输出。
            // 即使后面还有别的跳转，控制流图也只记录第一条终结指令，所以这一步保持图不变。
            std::deque<Instruction*>::iterator firstUnreachable = std::find_if(block.insts.begin(),
                block.insts.end(),
                [](Instruction* instruction) -> bool { return instruction->isTerminator(); });
            if (firstUnreachable == block.insts.end()) return;
            ++firstUnreachable;
            for (std::deque<Instruction*>::iterator position = firstUnreachable; position != block.insts.end();
                ++position)
                delete *position;
            block.insts.erase(firstUnreachable, block.insts.end());
        }

        Operand* knownDestination(const Block& block, const BrCondInst& branch)
        {
            if (branch.trueTar == branch.falseTar) return branch.trueTar;
            if (branch.cond->getType() == OperandType::IMMEI32)
                return static_cast<ImmeI32Operand*>(branch.cond)->value ? branch.trueTar : branch.falseTar;

            // 前端把 if (0) 翻译成两条指令：“0 和 0 是否不同？”以及“按答案跳转”。
            // 因此还要看紧邻跳转的比较，核对它的结果确实是这次跳转的条件。
            // 这里只识别前端把整数、浮点数字面量转为真假值的写法（见 type_convert.cpp）。
            if (block.insts.size() < 2) return nullptr;
            const Instruction* comparison = block.insts[block.insts.size() - 2];
            if (resultOf(comparison) != branch.cond) return nullptr;
            if (comparison->opcode == Operator::ICMP)
            {
                const IcmpInst* test = static_cast<const IcmpInst*>(comparison);
                if (test->dt == DataType::I32 && test->cond == ICmpOp::NE && test->rhs == getImmeI32Operand(0) &&
                    test->lhs->getType() == OperandType::IMMEI32)
                    return static_cast<ImmeI32Operand*>(test->lhs)->value ? branch.trueTar : branch.falseTar;
            }
            if (comparison->opcode == Operator::FCMP)
            {
                const FcmpInst* test = static_cast<const FcmpInst*>(comparison);
                // 按数值比较：+0 和 -0 都是假；非数（NaN）与零作无序不等比较时为真。
                if (test->dt == DataType::F32 && test->cond == FCmpOp::UNE && test->rhs == getImmeF32Operand(0) &&
                    test->lhs->getType() == OperandType::IMMEF32)
                    return static_cast<ImmeF32Operand*>(test->lhs)->value != 0.0F ? branch.trueTar : branch.falseTar;
            }
            return nullptr;
        }

        bool resolveKnownBranches(Function& function)
        {
            bool changed = false;
            for (const std::pair<const size_t, Block*>& block : function.blocks)
            {
                if (block.second->insts.empty()) continue;
                Instruction*& terminator = block.second->insts.back();
                if (terminator->opcode != Operator::BR_COND) continue;

                // 条件是立即数（immediate）时，落点已经确定；真假两路指向同一块时也一样。
                // 只改跳转本身。比较结果也可能被别处读取，等删除无使用者定义的步骤
                // 统一计数后再清理；若条件来自一次读入，读入这个动作仍然需要执行。
                BrCondInst* branch      = static_cast<BrCondInst*>(terminator);
                Operand*    destination = knownDestination(*block.second, *branch);
                if (!destination) continue;
                terminator = new BrUncondInst(destination);
                delete branch;
                changed = true;
            }
            return changed;
        }

        class Reachability
        {
            const Analysis::ControlFlowGraph& graph;
            std::vector<bool>                 reachable;

          public:
            explicit Reachability(const Analysis::ControlFlowGraph& controlFlowGraph)
                : graph(controlFlowGraph), reachable(graph.successors.size())
            {
                // 不能简单地看某块有几个前驱：一圈彼此跳转的块都可以有前驱，
                // 但从入口根本走不到这个圈。建图时从入口搜索过，后序表恰好收齐了所有可达块。
                for (size_t block : graph.postorder) reachable[block] = true;
            }

            bool removeUnreachableBlocks(Function& function) const
            {
                if (graph.postorder.size() == function.blocks.size()) return false;
                for (std::map<size_t, Block*>::iterator position = function.blocks.begin();
                    position != function.blocks.end();)
                {
                    if (reachable[position->first])
                    {
                        ++position;
                        continue;
                    }
                    // 函数拥有基本块，基本块拥有块内的指令。析构块会一起释放这些指令。
                    delete position->second;
                    position = function.blocks.erase(position);
                }
                return true;
            }

            bool hasEdge(size_t source, size_t destination) const
            {
                // A merge input belongs to an edge, not just to a reachable predecessor.
                // 例如原来有 0 → 1、0 → 2、1 → 2，确定 0 只去 1 后，三个块仍然都可达，
                // 但块 2 的 phi 必须去掉来自 0 的那一项。于是既要查起点也要查边。
                if (source >= reachable.size() || !reachable[source]) return false;
                const std::vector<size_t>& successors = graph.successors[source];
                return std::find(successors.begin(), successors.end(), destination) != successors.end();
            }
        };

        using IncomingValues = std::map<Operand*, Operand*>;

        Operand* singleIncomingValue(const PhiInst& merge, Replacements& replacements)
        {
            Operand* value = nullptr;
            for (const IncomingValues::value_type& incoming : merge.incomingVals)
            {
                Operand* candidate = replacements.resolve(incoming.second);
                // x = phi(7, x) 表示首次进入时拿 7，回到这里时沿用上一轮的 x。
                // 自己传给自己没有引入新值，所以这里每轮都是 7。若遇到两个不同的
                // 外来值，仍须根据从哪个前驱过来选择它们，保留这条合流指令。
                if (candidate == merge.res) continue;
                if (value && value != candidate) return nullptr;
                value = candidate;
            }
            return value;
        }

        class MergeRepair
        {
            std::vector<PhiInst*>                               pending;
            std::unordered_map<Operand*, std::vector<PhiInst*>> users;
            Replacements                                        replacements;

            void collect(Block& block, const Reachability& reachability)
            {
                for (Instruction* instruction : block.insts)
                {
                    if (instruction->opcode != Operator::PHI) break;
                    PhiInst* merge = static_cast<PhiInst*>(instruction);
                    pending.push_back(merge);
                    IncomingValues& inputs = merge->incomingVals;
                    for (IncomingValues::iterator incoming = inputs.begin(); incoming != inputs.end();)
                    {
                        if (!reachability.hasEdge(labelNumber(incoming->first), block.blockId))
                        {
                            incoming = inputs.erase(incoming);
                            continue;
                        }
                        // 反向记录“谁用了这个值”：一旦这个值被替换，只需通知相关的合流指令。
                        if (incoming->second->getType() == OperandType::REG) users[incoming->second].push_back(merge);
                        ++incoming;
                    }
                }
            }

            bool findCopies()
            {
                bool changed = false;
                while (!pending.empty())
                {
                    PhiInst* merge = pending.back();
                    pending.pop_back();
                    if (replacements.resolve(merge->res) != merge->res) continue;
                    Operand* value = singleIncomingValue(*merge, replacements);
                    if (!value) continue;
                    replacements.add(merge->res, value);
                    changed = true;

                    // 若 x 被 y 替代，z = phi(x, 7) 现在相当于 phi(y, 7)。把 z 加入工作表
                    // （worklist）重新检查，同时将来若 y 也变成 7，仍要记得通知 z。
                    std::unordered_map<Operand*, std::vector<PhiInst*>>::iterator found = users.find(merge->res);
                    if (found == users.end()) continue;
                    std::vector<PhiInst*> dependents = std::move(found->second);
                    users.erase(found);
                    for (PhiInst* dependent : dependents)
                    {
                        if (replacements.resolve(dependent->res) != dependent->res) continue;
                        pending.push_back(dependent);
                        if (value->getType() == OperandType::REG) users[value].push_back(dependent);
                    }
                }
                return changed;
            }

            void eraseCopies(Block& block)
            {
                // 所有合流指令都排在块开头。工作表处理完且所有使用处都已改写，再一起释放，
                // 这样前面的通知过程始终可以安全访问这些指令。
                std::deque<Instruction*>&                instructions = block.insts;
                const std::deque<Instruction*>::iterator afterMerges  = std::find_if(instructions.begin(),
                    instructions.end(),
                    [](Instruction* instruction) -> bool { return instruction->opcode != Operator::PHI; });
                const std::deque<Instruction*>::iterator removed =
                    std::remove_if(instructions.begin(), afterMerges, [&](Instruction* instruction) -> bool {
                        Operand* result = static_cast<PhiInst*>(instruction)->res;
                        if (replacements.resolve(result) == result) return false;
                        delete instruction;
                        return true;
                    });
                instructions.erase(removed, afterMerges);
            }

          public:
            bool run(Function& function, const Reachability& reachability)
            {
                for (const std::pair<const size_t, Block*>& block : function.blocks)
                    collect(*block.second, reachability);
                if (!findCopies()) return false;
                replacements.apply(function);
                for (const std::pair<const size_t, Block*>& block : function.blocks) eraseCopies(*block.second);
                return true;
            }
        };
    }  // namespace

    void RemoveUnreachableCodePass::runOnFunction(Function& function)
    {
        if (function.blocks.empty()) return;
        for (const std::pair<const size_t, Block*>& block : function.blocks) removeAfterTerminator(*block.second);
        if (resolveKnownBranches(function)) Analysis::analysisManager.invalidate(function);
        for (;;)
        {
            const Reachability reachability(*Analysis::analysisManager.get<Analysis::ControlFlowGraph>(function));
            const bool         removedBlocks = reachability.removeUnreachableBlocks(function);
            // 删边可能让 phi 只剩下常量，而这个常量又可能正是另一次跳转的条件。
            // 只有新改写了跳转才需要重新搜索；每次重来至少少一条条件跳转，过程一定会结束。
            const bool changedBranches = MergeRepair().run(function, reachability) && resolveKnownBranches(function);
            if (removedBlocks || changedBranches) Analysis::analysisManager.invalidate(function);
            if (!changedBranches) return;
        }
    }
}  // namespace ME
