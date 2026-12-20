#include <middleend/pass/memory_to_register.h>
#include <middleend/pass/analysis/dominance_information.h>
#include <middleend/pass/instruction_operands.h>
#include <algorithm>
#include <unordered_map>

namespace ME
{
    namespace
    {
        // 读代码时可以一直跟着这个例子：
        //   x = 1; if (condition) x = 2; return x;
        // 前端为 x 申请一个栈位置（alloca），两次写入（store），最后读取一次（load）。
        // 在静态单赋值形式（static single assignment）中，每个名字只有一处定义。
        // 我们让两次写入分别代表值 1 和 2，最后用一条合流指令（phi）选择实际到达的值。
        struct Variable
        {
            DataType            type;
            Operand*            currentValue;
            std::vector<size_t> writingBlocks;
            std::vector<size_t> blocksReadingBeforeWrite;

            // SysY 中未初始化的局部标量初值未指定；这里沿用本编译器的约定，选择同类型的零。
            // 这个起点只表示沿当前路径尚未赋值。循环回来的值由合流指令单独接收。
            explicit Variable(DataType elementType)
                : type(elementType),
                  currentValue(
                      type == DataType::F32 ? static_cast<Operand*>(getImmeF32Operand(0)) : getImmeI32Operand(0))
            {}

            void recordAccess(size_t blockNumber, bool isWrite)
            {
                // 按基本块、块内指令顺序扫描，同一个块的访问一定连在一起。
                // 第一次写入以后，后面的读都能在本块找到来源；只需关注之前的读。
                if (!writingBlocks.empty() && writingBlocks.back() == blockNumber) return;
                if (isWrite)
                    writingBlocks.push_back(blockNumber);
                else if (blocksReadingBeforeWrite.empty() || blocksReadingBeforeWrite.back() != blockNumber)
                    blocksReadingBeforeWrite.push_back(blockNumber);
            }

            bool needsIncomingValue() const
            {
                // 同块特例的判断重点是顺序。store 3; load 可以直接读到 3。
                // 反例：循环体内 load; 加一; store。哪怕读写都在同一个块，第二轮的
                // load 也要读到第一轮末尾的 store，所以要走完整算法。全程只读时始终取初值。
                return !writingBlocks.empty() && !blocksReadingBeforeWrite.empty();
            }
        };

        using VariablesByAddress = std::unordered_map<Operand*, Variable>;

        VariablesByAddress findCandidates(const Block& entry)
        {
            VariablesByAddress variables;
            for (Instruction* instruction : entry.insts)
            {
                if (instruction->opcode != Operator::ALLOCA) continue;
                const AllocaInst* allocation = static_cast<AllocaInst*>(instruction);
                // 入口处申请的标量在一次函数调用中只有一个存储位置。数组有很多元素，
                // 运行期才知道长度的分配也可能有多个元素，单个 currentValue 无法表示它们。
                if (!allocation->dims.empty() || allocation->elementCount) continue;
                const DataType type = allocation->dt;
                if (type == DataType::I32 || type == DataType::F32 || type == DataType::I1 || type == DataType::I8 ||
                    type == DataType::I64)
                    variables.try_emplace(allocation->res, type);
            }
            return variables;
        }

        void inspectAccess(VariablesByAddress& variables, Instruction* instruction, size_t blockNumber)
        {
            Operand* address;
            DataType accessedType;
            if (instruction->opcode == Operator::LOAD)
            {
                const LoadInst* load = static_cast<LoadInst*>(instruction);
                address              = load->ptr;
                accessedType         = load->dt;
            }
            else if (instruction->opcode == Operator::STORE)
            {
                const StoreInst* store = static_cast<StoreInst*>(instruction);
                // store 的两个参数容易混淆：往某地址写入一个数是正常访问；
                // 把地址本身存到别处，别处就能间接修改同一变量，这叫地址逃逸（address escape）。
                variables.erase(store->val);
                address      = store->ptr;
                accessedType = store->dt;
            }
            else
            {
                // 传给函数、参与地址运算等用途都需要保留实际地址。先查完整个函数再动手，
                // 才能在最后一条指令暴露地址时，仍然保留它前面的所有读写。
                forEachUse(instruction, [&](Operand* operand) -> void { variables.erase(operand); });
                return;
            }
            VariablesByAddress::iterator candidate = variables.find(address);
            if (candidate == variables.end()) return;
            if (candidate->second.type != accessedType)
                variables.erase(candidate);
            else
                candidate->second.recordAccess(blockNumber, instruction->opcode == Operator::STORE);
        }

        // 一个块对每个变量可能有三种标记。逐个变量处理时，写入该变量的地址作为标记，
        // 旧变量的标记自然失效。这样就能复用一张表，省去每处理一个变量都清空整张表的开销。
        // 候选筛选已经结束，从现在起，表中 Variable 对象的地址保持稳定。
        struct BlockMarks
        {
            Variable* written     = nullptr;
            Variable* liveAtEntry = nullptr;
            Variable* merged      = nullptr;
        };

        struct Merge
        {
            Variable* variable;
            PhiInst*  instruction;
        };

        using BlockMerges = std::vector<std::vector<Merge>>;

        void markLiveEntries(
            Variable& variable, const Analysis::ControlFlowGraph& graph, std::vector<BlockMarks>& marks)
        {
            // Pruned construction: only live entries need a merge, even at a dominance frontier.
            // 入口活跃（live-in）：从块入口出发，有一条路能在下次覆盖之前读到这个值。
            // 从先读后写的块倒着找。若前驱块中有写，传给后继的是新值，追踪到这里就够了。
            // 若前驱自身也先读后写，它已经独立加入待处理列表，仍会追踪它读到的旧值。
            for (size_t block : variable.writingBlocks) marks[block].written = &variable;
            for (size_t block : variable.blocksReadingBeforeWrite) marks[block].liveAtEntry = &variable;
            std::vector<size_t> pending = variable.blocksReadingBeforeWrite;
            while (!pending.empty())
            {
                const size_t block = pending.back();
                pending.pop_back();
                for (size_t predecessor : graph.predecessors[block])
                {
                    BlockMarks& previous = marks[predecessor];
                    if (previous.written == &variable || previous.liveAtEntry == &variable) continue;
                    previous.liveAtEntry = &variable;
                    pending.push_back(predecessor);
                }
            }
        }

        void placeMerges(Function& function, Variable& variable, const Analysis::ControlFlowGraph& graph,
            const Analysis::DominanceInformation& dominance, std::vector<BlockMarks>& marks, BlockMerges& merges)
        {
            // Background: https://courses.cs.cornell.edu/courses/cs4120/2026sp/notes/reachdef/
            // 支配边界（dominance frontier）提示我们：从写入块出发，走到哪里时会遇上
            // 另一条可能绕开这次写入的路？开头例子中，写 2 的分支和跳过它的路径在 return 汇合。
            // 只有入口赋值的变量往往连一个这样的汇合点都没有，可直接跳过活跃性分析。
            const std::vector<std::set<int>>& frontiers = dominance.getDominanceFrontier();
            if (std::none_of(variable.writingBlocks.begin(), variable.writingBlocks.end(), [&](size_t block) -> bool {
                    return !frontiers[block].empty();
                }))
                return;
            markLiveEntries(variable, graph, marks);

            // 汇合点的两条来路可能带来不同的值，phi 为选出的值起一个新名字。
            // 新名字也是一次定义，因此还要检查它自己的边界；这就是迭代支配边界
            // （iterated dominance frontier）。每块每变量只插一次，遇到环也会结束。
            std::vector<size_t> definitions = variable.writingBlocks;
            while (!definitions.empty())
            {
                const size_t block = definitions.back();
                definitions.pop_back();
                for (int join : frontiers[block])
                {
                    BlockMarks& destination = marks[join];
                    if (destination.liveAtEntry != &variable || destination.merged == &variable) continue;
                    destination.merged = &variable;
                    Operand* result    = getRegOperand(function.getNewRegId());
                    merges[join].push_back({&variable, new PhiInst(variable.type, result)});
                    if (destination.written != &variable) definitions.push_back(join);
                }
            }
        }

        struct SavedValue
        {
            Variable* variable;
            Operand*  value;
        };

        struct Subtree
        {
            size_t blockNumber;
            size_t savedValueCount;
        };

        class Renaming
        {
            VariablesByAddress&     variables;
            Replacements            replacements;
            std::vector<SavedValue> history;

            void assign(Variable& variable, Operand* value)
            {
                // 同块特例中每次读取前都有本块自己的赋值，进入下一个块时旧值自然被覆盖。
                // 其余变量要保留历史，用于稍后切换到支配树上的另一个分支。
                if (variable.needsIncomingValue()) history.push_back({&variable, variable.currentValue});
                variable.currentValue = value;
            }

            bool rewrite(Instruction* instruction)
            {
                // 返回 true 表示这条内存指令的作用已经记录在表中，可以从块里移除。
                // 例如 store 3; a = load; store 7; b = load，得到 a → 3、b → 7。
                // 第二次写只改变之后的读取，之前读到的 a 仍然代表 3。
                if (instruction->opcode == Operator::ALLOCA)
                    return variables.count(static_cast<AllocaInst*>(instruction)->res) != 0;
                if (instruction->opcode == Operator::LOAD)
                {
                    const LoadInst*              load   = static_cast<LoadInst*>(instruction);
                    VariablesByAddress::iterator source = variables.find(load->ptr);
                    if (source == variables.end()) return false;
                    replacements.add(load->res, source->second.currentValue);
                    return true;
                }
                if (instruction->opcode != Operator::STORE) return false;
                const StoreInst*             store       = static_cast<StoreInst*>(instruction);
                VariablesByAddress::iterator destination = variables.find(store->ptr);
                if (destination == variables.end()) return false;
                assign(destination->second, store->val);
                return true;
            }

            void rewriteMemoryOperations(Block& block)
            {
                // 顺序很重要：处理到每条 load 时，表中应当恰好是最近一次 store 写入的值。
                eraseInstructionsIf(block, [this](Instruction* instruction) -> bool { return rewrite(instruction); });
            }

            void renameAlongDominatorTree(Function& function, const Analysis::ControlFlowGraph& graph,
                const Analysis::DominanceInformation& dominance, const BlockMerges& merges)
            {
                // 沿支配树（dominator tree）向下走，父块末尾的定义在孩子入口一定可用。
                // 每个孩子记住同一个历史长度。离开一个子树时，逐项撤销到这个长度，
                // 防止 if 的一侧改写 x 后，另一侧也错误地看到这个新值。
                std::vector<Subtree> pending;
                for (const std::pair<const size_t, Block*>& block : function.blocks)
                    if (dominance.getImmediateDominators()[block.first] == -1) pending.push_back({block.first, 0});
                while (!pending.empty())
                {
                    const Subtree subtree = pending.back();
                    pending.pop_back();
                    while (history.size() > subtree.savedValueCount)
                    {
                        const SavedValue saved       = history.back();
                        saved.variable->currentValue = saved.value;
                        history.pop_back();
                    }

                    const size_t number = subtree.blockNumber;
                    Block&       block  = *function.blocks.at(number);
                    // 合流指令发生在块入口，所以本块第一条 load 读到的是刚合流的值。
                    for (const Merge& merge : merges[number])
                    {
                        assign(*merge.variable, merge.instruction->res);
                        block.insertFront(merge.instruction);
                    }
                    rewriteMemoryOperations(block);

                    // 填输入时走真实的控制流边，而非支配树边！沿一条边带走的是本块最后的值。
                    // 循环体可以在循环头之后才处理：所有 phi 已预先创建，随后再补回边的输入。
                    for (size_t successor : graph.successors[number])
                        for (const Merge& merge : merges[successor])
                            merge.instruction->addIncoming(merge.variable->currentValue, getLabelOperand(number));
                    for (int child : dominance.getDominatorTree()[number])
                        pending.push_back({static_cast<size_t>(child), history.size()});
                }
            }

          public:
            explicit Renaming(VariablesByAddress& candidates) : variables(candidates) {}

            void run(Function& function, const Block& entry)
            {
                if (std::none_of(variables.begin(),
                        variables.end(),
                        [](const VariablesByAddress::value_type& candidate) -> bool {
                            return candidate.second.needsIncomingValue();
                        }))
                {
                    // 整个函数都满足同块特例：按指令顺序做一次替换即可，省下支配树和合流表。
                    for (const std::pair<const size_t, Block*>& block : function.blocks)
                        rewriteMemoryOperations(*block.second);
                }
                else
                {
                    const Analysis::ControlFlowGraph& graph =
                        *Analysis::analysisManager.get<Analysis::ControlFlowGraph>(function);
                    const Analysis::DominanceInformation& dominance =
                        *Analysis::analysisManager.get<Analysis::DominanceInformation>(function);
                    BlockMerges             merges(graph.successors.size());
                    std::vector<BlockMarks> marks(graph.successors.size());
                    // 按申请栈位置的顺序分配新名字。散列表只做查找，地址变化也不会影响寄存器编号。
                    for (Instruction* instruction : entry.insts)
                    {
                        if (instruction->opcode != Operator::ALLOCA) continue;
                        VariablesByAddress::iterator candidate =
                            variables.find(static_cast<AllocaInst*>(instruction)->res);
                        if (candidate != variables.end() && candidate->second.needsIncomingValue())
                            placeMerges(function, candidate->second, graph, dominance, marks, merges);
                    }
                    renameAlongDominatorTree(function, graph, dominance, merges);
                }
                // 统一改写所有使用处，包括前端为短路求值等生成的旧 phi，以及后来才确定的回边值。
                replacements.apply(function);
            }
        };
    }  // namespace

    void MemoryToRegisterPass::runOnFunction(Function& function)
    {
        const Block* entry = function.getBlock(0);
        if (!entry) return;
        VariablesByAddress variables = findCandidates(*entry);
        if (variables.empty()) return;
        for (const std::pair<const size_t, Block*>& block : function.blocks)
            for (Instruction* instruction : block.second->insts) inspectAccess(variables, instruction, block.first);
        if (!variables.empty()) Renaming(variables).run(function, *entry);
    }
}  // namespace ME
