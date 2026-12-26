#include <middleend/pass/remove_unreachable_code.h>
#include <middleend/pass/analysis/control_flow_graph.h>
#include <middleend/pass/instruction_operands.h>
#include <algorithm>
#include <unordered_map>

namespace ME
{
    // 从文件末尾的 runOnFunction 顺着调用读。用 examples/lab4_basics.sy 的 knownBranch
    // 在纸上画一遍：Block0 是入口，以下把 Block1 简写为 1，a、b 代表两个加减结果。
    //   1: if (take) 去 2，否则去 3
    //   2: a = n + 4，去 4          3: b = n - 4，去 4
    //   4: 返回 x（从 2 来取 a，从 3 来取 b）
    // optimize.cpp 两次调用本遍历。第一次只能看到从内存读出的 take，先留着两条路。
    // 内存提升后，判断变成 1 != 0，块 4 用 x = phi([a, 2], [b, 3]) 选值。第二次：
    //   resolveKnownBranches      1 必去 2，去掉 1 → 3；
    //   removeUnreachableBlocks   从 0 只走得到 0、1、2、4，连同减法一起删去块 3；
    //   MergeRepair               划掉 [b, 3]，x 总等于 a，直接返回 a。
    // 最终 IR 里还能看到 2 → 4：删掉一条路和把沿途的块拼成一块是两件事。
    namespace
    {
        void removeAfterTerminator(Block& block)
        {
            // 基本块（basic block）里按顺序执行，第一条终结指令（terminator）就会让程序
            // 跳走或返回。前端生成语句时通常已在此停笔；可以在 tests/optimizer_ir_test.cpp
            // 的 checkSparseGraphAndEscapingAddress 看到手工接在跳转之后的 ret 99。
            // 即使后面还有别的跳转，控制流图也只记录第一条终结指令，所以这一步保持图不变。
            std::deque<Instruction*>::iterator firstUnreachable = std::find_if(block.insts.begin(),
                block.insts.end(),
                [](Instruction* instruction) -> bool { return instruction->isTerminator(); });
            if (firstUnreachable == block.insts.end()) return;
            // find_if 找到的是要留下的最后一条。向后挪一格，才是第一个该删的位置。
            // insts 里存的是指针，delete 释放指令对象，erase 再从列表中移除指针。
            ++firstUnreachable;
            for (std::deque<Instruction*>::iterator position = firstUnreachable; position != block.insts.end();
                ++position)
                delete *position;
            block.insts.erase(firstUnreachable, block.insts.end());
        }

        Operand* knownDestination(const Block& block, const BrCondInst& branch)
        {
            // br i1 条件, label 真目标, label 假目标。能确定落点就返回对应标签；
            // nullptr 表示保留原跳转。先看两个目标是否相同，再看条件是否直接写成
            // 立即数（immediate，即写在指令里的常数）。
            if (branch.trueTar == branch.falseTar) return branch.trueTar;
            if (branch.cond->getType() == OperandType::IMMEI32)
                return static_cast<ImmeI32Operand*>(branch.cond)->value ? branch.trueTar : branch.falseTar;

            // knownBranch 提升后仍有两条指令：c = icmp ne i32 1, 0 和 br i1 c, ...
            // c 是个名字，前面的立即数判断看不到 1。icmp 是整数比较，ne 是“不相等”。
            // 因此还要看紧邻跳转的比较，核对它的结果确实是这次跳转的条件。
            // 这里只识别前端将整数、浮点数与零比较来判断真假的写法（见 type_convert.cpp）。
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
                // fcmp une 是浮点“无序或不等”（unordered or not equal）比较。
                // 与零比较时，+0 和 -0 都是假；遇到非数（NaN）就属于“无序”，结果为真。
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

                // terminator 是对块末尾那个指针的引用，给它赋值就换掉了块里的跳转。
                // 只改跳转本身。knownBranch 中的 icmp 此时还在，等 remove_unused_definitions.cpp
                // 统计出结果无人使用时才删除。若条件来自一次读入，读入这个动作仍然需要执行。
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
                // 看“有没有别的块跳进来”会漏掉孤岛。例如 0 → 1 → 返回，另有 2 ↔ 3，
                // 则 2、3 互为前驱，却都走不到。建图时只从 0 开始搜索，后序表（postorder）
                // 依次收录搜索完成的 1、0。改成按块号查的表就是 [真, 真, 假, 假]。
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
                    // erase 已返回下一个位置；这里再 ++ 就会漏查紧跟着的块。保留原块号，
                    // 所以开头例子删除 3 之后仍能用 4 查询这张图。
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

        // 读 IR 时 [a, %Block2] 是“从块 2 来就选值 a”。C++ 为了按块查找反过来存：
        // incoming->first 是前驱标签 %Block2，incoming->second 是这条边带来的值 a。
        using IncomingValues = std::map<Operand*, Operand*>;

        Operand* singleIncomingValue(const PhiInst& merge, Replacements& replacements)
        {
            // “一个值”可以来自多条边。先查替换表，把 phi(t, 7) 中已知的 t → 7 代进去，
            // 得到 phi(7, 7)。value 记住第一个有效候选；其余候选只需和它比较。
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
            // 若只见到自引用，value 仍为空，没有可用的替代值。
            return value;
        }

        // 先看 run：收集合流指令 → 找出能直接替换的结果 → 改写使用处 → 删除多余指令。
        // 试试把这四行放入 int f(int k) 的函数体。右列是提升后每个 if 结束处的合流：
        //   int y = 7; if (k) y = 7;                y = phi(7, 7)
        //   int x = y; if (k) x = y;                x = phi(y, y)
        //   int z = x; if (k) z = 7;                z = phi(x, 7)
        //   if (z) return 8; return 9;              代入 z 的值后，还能走到 return 9 吗？
        //
        //   pending：还要检查哪些 φ？它是工作表（worklist），从末尾取一条处理。
        //   users：谁的 φ 输入是 x？沿反方向查 users[x] 能找到定义 z 的那条指令。
        //   replacements：哪些名字已有替身？例如 x → y。普通加法、返回等最后统一改写。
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
                        // 只为还存在的边登记使用者。寄存器名稍后可能被替换，常数 7 已经确定。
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
                    // 两个输入先后改变，可能把同一条 φ 放进来两次。已有替代值就跳过，
                    // 即使替代值本身后来又改名，resolve 也会顺着链查到最新的名字。
                    if (replacements.resolve(merge->res) != merge->res) continue;
                    Operand* value = singleIncomingValue(*merge, replacements);
                    if (!value) continue;
                    replacements.add(merge->res, value);
                    changed = true;

                    // 上例按块号收集后，pending 是 [y, x, z]，每次从右端取：
                    //   取 z：还不知道 x 是否等于 7，暂时留着 z。
                    //   取 x：记下 x → y。把 users[x] 里的 z 放回待查表，同时转登记到
                    //         users[y]，因为 z 现在等于 phi(y, 7)。再查 z 时仍须等 y 的答案。
                    //   取 y：记下 y → 7。借助 users[y] 再次通知 z，这回 z → 7 也确定了。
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
                // remove_if 只把留下的指针挤到这段的前面，返回第一个空位 removed。
                // erase 再收掉 [removed, afterMerges) 这一截，后面的普通指令原样保留。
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
                // 返回值回答“有没有把某个 φ 的结果换成另一个值”。collect 即使删掉一条
                // 输入，余下的值仍可能各不相同，此时分支读到的还是原来的寄存器名。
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
        // 分析管理器会复用上次的图。改写跳转后先让旧图失效（invalidate），
        // 否则第一轮 get 仍可能沿刚删掉的 1 → 3 去搜索。
        if (resolveKnownBranches(function)) Analysis::analysisManager.invalidate(function);
        for (;;)
        {
            const Reachability reachability(*Analysis::analysisManager.get<Analysis::ControlFlowGraph>(function));
            const bool         removedBlocks = reachability.removeUnreachableBlocks(function);
            // 对照两个循环：findCopies 追踪 φ 到 φ 的改名，这里的循环追踪 φ 到跳转的影响。
            // 上例把 z 替换成 7，if (z) 就只走真分支；下一轮删去 return 9 所在的块。
            // && 左边为真时才重新查跳转，因为这时才有新的替代值可供判断。
            const bool changedBranches = MergeRepair().run(function, reachability) && resolveKnownBranches(function);
            // 删块、改跳转都会让缓存过期；单删入口走不到的块，原来能走的路仍然全在，
            // 所以只有改了跳转才重搜。每次重来至少少一条条件跳转，过程一定会结束。
            if (removedBlocks || changedBranches) Analysis::analysisManager.invalidate(function);
            if (!changedBranches) return;
        }
    }
}  // namespace ME
