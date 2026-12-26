#include <middleend/pass/memory_to_register.h>
#include <middleend/pass/analysis/dominance_information.h>
#include <middleend/pass/instruction_operands.h>
#include <algorithm>
#include <unordered_map>

namespace ME
{
    namespace
    {
        // 对照 examples/lab4_basics.sy 的 choose，先只跟踪 x。下文 B1 就是输出中的 Block1。
        // B0 为 x 申请一个栈位置（alloca）。之后写入（store）和读取（load）都用这个地址：
        //   B1: x = 1; if (flag)  ──真──→  B2: x = 2;
        //             │ 假                      │
        //             └─────────→ B3 ←──────────┘
        //   B3: int discarded = (x + 10) * 3; return x;   两处都要读 x
        //
        // 沿 B1 → B3 来，读到 1；沿 B2 → B3 来，读到 2。可以让 B3 在入口只选一次：
        //   %reg_11 = phi i32 [ 1, %Block1 ], [ 2, %Block2 ]
        // 这条合流指令（phi，写作 φ）看的是刚走过的边。两处读 x 都可以直接用它的结果。
        // 静态单赋值（static single assignment，SSA）要求每个结果名在代码里只定义一次。
        // 原来 x 的地址已有一个固定的名字，地址里的数却能反复写。现在连每次读到的值也能
        // 直接指向一处定义。“静态”指看代码：同一条 φ 放在循环头时可以每轮选出不同的值。
        //
        // 每个候选地址对应一份 Variable。先用两个列表记录哪些块会写、哪些块需要读进来的值；
        // 改写时再用 currentValue 记下“此刻若读它，就该用哪个常量或结果名”。
        struct Variable
        {
            DataType            type;
            Operand*            currentValue;
            std::vector<size_t> writingBlocks;
            std::vector<size_t> blocksReadingBeforeWrite;

            // SysY 中未初始化的局部标量初值未指定；这里沿用本编译器的约定，浮点用 0.0，整数用 0。
            // 这个起点只表示沿当前路径尚未赋值。循环回来的值由合流指令单独接收。
            explicit Variable(DataType elementType)
                : type(elementType),
                  currentValue(
                      type == DataType::F32 ? static_cast<Operand*>(getImmeF32Operand(0)) : getImmeI32Operand(0))
            {}

            void recordAccess(size_t blockNumber, bool isWrite)
            {
                // 读写按块分组，每个块内按指令顺序扫描。back() 是列表末项；拿它和块号比较
                // 就能去重。choose 的 B3 读了 x 两次，blocksReadingBeforeWrite 仍只记一次 3。
                // 第一次写入以后，后面的读都能在本块找到来源。这里跳过后续访问只为统计块号；
                // 真正改写时 rewrite 仍会处理每次写入，否则 store 3; store 7; load 就会误读成 3。
                if (!writingBlocks.empty() && writingBlocks.back() == blockNumber) return;
                if (isWrite)
                    writingBlocks.push_back(blockNumber);
                else if (blocksReadingBeforeWrite.empty() || blocksReadingBeforeWrite.back() != blockNumber)
                    blocksReadingBeforeWrite.push_back(blockNumber);
            }

            bool needsIncomingValue() const
            {
                // 同块特例的判断重点是顺序。即使多个块都读写 x，只要每次读之前本块都写过，
                // 就能直接用本块最近一次写入的值。只有写、从未读的 discarded 也满足这个条件。
                // 反例：循环体内 load; 加一; store。哪怕读写都在同一个块，第二轮的
                // load 也要读到第一轮末尾的 store，所以要走完整算法。全程只读时始终取初值。
                // 可对照 tests/optimizer_ir_test.cpp 的 checkReadBeforeWriteOnSelfLoop。
                return !writingBlocks.empty() && !blocksReadingBeforeWrite.empty();
            }
        };

        // 表的键是 alloca 产生的地址操作数。以 choose 为例，%reg_3 表示 x 的地址，
        // %reg_7 是从该地址读出的一个值；查表用前者。框架的 OperandFactory 为同一寄存器号
        // 复用同一个 Operand 对象，所以在一个函数内可直接拿 Operand* 做键。
        using VariablesByAddress = std::unordered_map<Operand*, Variable>;

        VariablesByAddress findCandidates(const Block& entry)
        {
            VariablesByAddress variables;
            for (Instruction* instruction : entry.insts)
            {
                if (instruction->opcode != Operator::ALLOCA) continue;
                const AllocaInst* allocation = static_cast<AllocaInst*>(instruction);
                // 先按 opcode 确认指令种类，才能把通用指针看成 AllocaInst* 读取专有字段。
                // 入口块只执行一次；若在循环体里申请，每轮可能得到新的位置。
                // dims 记录固定数组的维度，elementCount 表示另给了元素个数（可能运行时才知道）。
                // 本算法只用一个 currentValue，故两种分配都留在内存中，哪怕数组长度恰为 1。
                if (!allocation->dims.empty() || allocation->elementCount) continue;
                // 剩下只接收下列整数和浮点类型。try_emplace 用结果地址作键，用 type 构造 Variable。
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
                // store i32 1, ptr %p：val 是常量 1，ptr 才是 %p。候选表只用地址作键，%p 留在表中。
                // store ptr %p, ptr %q：这次 val 才是 %p。别处可以从 %q 取回 %p 再改它指向的数，
                // 这叫地址逃逸（address escape）。erase 让 %p 退出候选，原有指令全都还在。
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
            // find 结果指向一对“地址、记录”，second 是其中的 Variable；end() 表示查无此项。
            // 读写类型也须和申请时一致。例如只读一个字节时，拿整个 32 位整数替换就改变了含义。
            VariablesByAddress::iterator candidate = variables.find(address);
            if (candidate == variables.end()) return;
            if (candidate->second.type != accessedType)
                variables.erase(candidate);
            else
                candidate->second.recordAccess(blockNumber, instruction->opcode == Operator::STORE);
        }

        // marks[块号] 是处理当前变量的草稿。用 &variable（编译器中 Variable 对象的地址）
        // 代替 true，换一个变量时只要比较指针就能忽略旧标记，省去每次清空整张表的开销。
        // 候选筛选已经结束，Variable 对象的地址保持稳定。它和被编译程序里 x 的地址是两回事。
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

        // merges[块号] 则要保留所有变量的结果。一个块可能既要给 x 选值，又要给 y 选值。
        // 先创建有结果名的空 φ，等所有变量的位置都定下来，再沿跳转边填入各自的输入。
        using BlockMerges = std::vector<std::vector<Merge>>;

        void markLiveEntries(
            Variable& variable, const Analysis::ControlFlowGraph& graph, std::vector<BlockMarks>& marks)
        {
            // Pruned construction: only live entries need a merge, even at a dominance frontier.
            // 入口活跃（live-in）：从块入口出发，有一条路能在下次覆盖之前读到这个值。
            // 从需要读入值的块倒着找（包括只读的块）。若前驱有写，传给后继的是新值，
            // 追踪到这里就够了。例：choose 的 x 从 B3 往回找，B1 和 B2 都写过，只有 B3 标为活跃。
            // 若前驱自身也先读后写，它已经独立加入待处理列表，仍会追踪它读到的旧值。
            // 若中间隔了几个只负责跳转的块，仍须向前追：值要穿过这些块才能到达读取处。
            // 加入 pending 前就标记 liveAtEntry，遇到环时同一块也只处理一次。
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
            // 若从入口去某块的每条路都经过 A，就说 A 支配（dominate）该块。A 的支配边界
            // （dominance frontier）提示我们：A 的定义能沿某条边到达哪里，却未必是唯一来源？
            // choose 中 B2 写 2，B3 也可绕过 B2，故 frontiers[2] 含 3；而 B1 必经，边界为空。
            // std::none_of 在每个写入块的边界都为空时成立。比如 flag 只在 B0 写，虽然 B1
            // 跨块读取它，仍只有一个来源；这里跳过 φ 布置，后面照常重命名。
            const std::vector<std::set<int>>& frontiers = dominance.getDominanceFrontier();
            if (std::none_of(variable.writingBlocks.begin(), variable.writingBlocks.end(), [&](size_t block) -> bool {
                    return !frontiers[block].empty();
                }))
                return;
            markLiveEntries(variable, graph, marks);

            // 用活跃性剪枝（pruned SSA）。把 choose 中的代码换成：
            //   x = 1; if (flag) { putint(x); x = 2; } x = 9; return x;
            // B2 的 putint 要读 B1 传来的值，仍须跨块处理。但 B3 一进来就写 9，入口的旧值
            // 已经用不上了。即使 B3 仍在 B2 的支配边界里，liveAtEntry 这关也会省掉 φ。
            //
            // 为什么要把插入 φ 的块也放回 definitions？试着画两层 if：
            //   x = 1; if (a) { if (b) x = 2; putint(x); } return x;
            // 内层汇合先选出供 putint 用的值。这个结果又会和绕过外层 if 的 1 在 return 汇合。
            // 所以 φ 自己也是新定义，还要查它的边界；这就是迭代支配边界（iterated dominance
            // frontier）。merged 保证每个块对该变量只插一次，遇到环也会结束。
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
                    // 原本就有写入的块已列在最初的 definitions 中，它的边界只需考察一次。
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

        // 重命名（renaming）把每处读操作换成那一刻可用的值。区分两本账：
        //   history 记录“进入这段代码以前，x 代表什么”，换到另一条路径时要撤销本段赋值。
        //   replacements 记录“某条 load 的结果改用什么”，该结果名只定义一次，结论永久有效。
        class Renaming
        {
            VariablesByAddress&     variables;
            Replacements            replacements;
            std::vector<SavedValue> history;

            void assign(Variable& variable, Operand* value)
            {
                // 需要把值带进块的变量才要记历史。其余变量要么在读取前一定有本块的新写入，
                // 要么从未被写入、始终保持初值；切换到别的块时可以省去恢复操作。
                if (variable.needsIncomingValue()) history.push_back({&variable, variable.currentValue});
                variable.currentValue = value;
            }

            bool rewrite(Instruction* instruction)
            {
                // 返回 true 表示调用者可以删掉这条指令。对照 straight 的 -O0 输出：
                //   store 4            → currentValue = 4
                //   %reg_2 = load ...  → 记下 %reg_2 改用 4
                //   %reg_3 = add ...   → 保留加法；稍后把它的输入 %reg_2 换成 4
                //   store %reg_3       → currentValue = %reg_3，之前读到的 %reg_2 仍代表 4
                //   %reg_4 = load ...  → 记下 %reg_4 改用 %reg_3，最终返回的是加法结果
                // 整个过程只需知道结果的名字，编译器在此处甚至无需算出 4 + 3 等于几。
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
                // 按原顺序遍历：读到某处时，表里是本块最近一次写入；若本块还没写，就用入口值。
                eraseInstructionsIf(block, [this](Instruction* instruction) -> bool { return rewrite(instruction); });
            }

            void renameAlongDominatorTree(Function& function, const Analysis::ControlFlowGraph& graph,
                const Analysis::DominanceInformation& dominance, const BlockMerges& merges)
            {
                // 两种边回答两个问题。对照 choose：
                //   控制流图（control flow graph）：0→1，1→2，1→3，2→3   哪些块直接跳到 B3？B1、B2。
                //   支配树（dominator tree）：0→1，1→2，1→3   去 B3 必经哪些更早的块？B0、B1。
                // 沿树向下，孩子可继承父块末尾的定义。到达有 φ 的块时，再用 φ 的结果接替旧值。
                // pending 像一摞待办卡，后放的先取。每张卡记着“从父块出发时 history 有多长”。
                std::vector<Subtree> pending;
                for (const std::pair<const size_t, Block*>& block : function.blocks)
                    if (dominance.getImmediateDominators()[block.first] == -1) pending.push_back({block.first, 0});
                while (!pending.empty())
                {
                    const Subtree subtree = pending.back();
                    pending.pop_back();
                    // B1 处理完有两条历史（flag、x）。按当前树的顺序，先压 B2 再压 B3，
                    // 故先处理 B3：把 x 从 1 改成 φ 的结果，历史增至 3。轮到 B2，撤回到 2 条，
                    // x 又是 1。撤销的只是表中绑定；B3 里已经登记的替换仍然有效。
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

                    // 填 φ 走真实的控制流边：处理完 B1 就填 [1, B1]，处理完 B2 再填 [2, B2]。
                    // B3 的 φ 可能还没插进块，也可能已被使用；merges 里始终指向同一条指令。
                    // 循环同理：先在循环头用 φ 的结果算 next，走到回边再补上 [next, 循环体]。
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
                // 整个函数一起选路线。choose 中各列表的元素是块号；{} 表示空列表。
                //   变量        writingBlocks   blocksReadingBeforeWrite   needsIncomingValue()
                //   flag        {0}             {1}                        true  （跨块，单一来源）
                //   x           {1, 2}          {3}                        true  （跨块，多条来路）
                //   discarded   {3}             {}                         false （只有写）
                // std::none_of 问“所有变量都能在本块解决吗？”choose 会走 else；
                // straight 的 x 是 {1} 和 {}，走第一个分支。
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
                    // 按入口块中 alloca 指令的排列顺序分配新名字。散列表只做查找，地址变化
                    // 也不会影响寄存器编号。注意前端用 insertFront，排列顺序可能和源声明相反。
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
                // 为什么最后统一替换？处理循环头时，回边上的指令可能还没见到。等 φ 填完整，
                // apply 一次就能改到每个使用处，包括新增的回边输入和前端为短路求值生成的旧 φ。
                // 删除 load 后仍能按结果名查表，因为操作数由 OperandFactory 持有，独立于指令。
                //
                // 例如 choose 的 %reg_7、%reg_10 都改用 %reg_11。此时 discarded 的写入已删，
                // 它的加法、乘法还在，接着看 remove_unused_definitions.cpp 怎样从乘法开始清理。
                // 再看 knownBranch：take 的读取被换成 1，remove_unreachable_code.cpp 才能确定走哪边。
                replacements.apply(function);
            }
        };
    }  // namespace

    void MemoryToRegisterPass::runOnFunction(Function& function)
    {
        // 阅读入口。第一步只提名：从函数入口找出可用一个值表示的局部存储位置。
        const Block* entry = function.getBlock(0);
        if (!entry) return;
        VariablesByAddress variables = findCandidates(*entry);
        if (variables.empty()) return;
        // 第二步检查所有用途并统计读写：每个块都是一对（块号 first，块指针 second）。
        for (const std::pair<const size_t, Block*>& block : function.blocks)
            for (Instruction* instruction : block.second->insts) inspectAccess(variables, instruction, block.first);
        // 第三步才动手。剩下的每个地址都只经由类型一致的直接读写访问，可以逐一替换。
        if (!variables.empty()) Renaming(variables).run(function, *entry);
    }
}  // namespace ME
