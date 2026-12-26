#include <middleend/pass/loop_invariant_code_motion.h>
#include <middleend/pass/analysis/dominance_information.h>
#include <middleend/pass/instruction_operands.h>
#include <algorithm>
#include <unordered_set>

namespace ME
{
    namespace
    {
        // 第一次读，从文件末尾 runOnFunction → LoopMotion::run 看起；再回头看 EntryGuard 怎样改图。
        // 用 examples/optimization.sy 的 stableMemory 跟一遍：把 weight = twiceAt(values, position)
        // 从每轮一次改成至多一次，先分别回答：
        //   ① 谁能改写 values？调用还有输出等副作用（side effect）吗？看 memoryOperations。
        //   ② values 的地址和 position 每轮都相同吗？用 availability 查输入从哪里来。
        //   ③ 原程序在哪些路径上一定会调用它？guaranteed 给出可以提前到的位置。
        // 输入 9 1 时每轮都取 2 * 5；输入 0 100000000 时连第一轮都跳过，一次读取也应当省掉。
        //
        // 枚举顺序就是从早到晚的顺序，earliestPlacement 会用 std::max 合并多个限制。
        enum class Placement
        {
            BeforeTest,  // 进入循环头前即可计算。
            OnEntry,     // 只有第一次判断确认会进入循环体，才能计算。
            InLoop       // 仍须留在原处。
        };

        struct Movement
        {
            Instruction* instruction;
            Placement    placement;
        };

        // 前置块（preheader）是“只在进入这个循环时经过一次”的块。
        // 若已有一条专用直达边，跳转前的位置就可用；否则先把所有外部入口接到新块上。
        // 回边仍然直接回循环头，这正是外提的工作只执行一次的原因。
        // 即使只有一个入口前驱，若它也可能转到别处，把工作塞在条件跳转前就会让另一条路也做这份工作。
        // 因此下方只复用无条件跳转的单个前驱；其余情形只改通向循环头的边。
        Block* preparePreheader(Function& function, const Analysis::NaturalLoop& loop)
        {
            Block* first = loop.entries.front();
            if (loop.entries.size() == 1 && first->insts.back()->opcode == Operator::BR_UNCOND) return first;

            Block*   preheader   = function.createBlock();
            Operand* newLabel    = getLabelOperand(preheader->blockId);
            Operand* headerLabel = getLabelOperand(loop.header->blockId);
            for (Block* entry : loop.entries)
                forEachTarget(entry->insts.back(), [&](Operand*& target) -> void {
                    if (target == headerLabel) target = newLabel;
                });

            // 原来从甲进入时 index=2，从乙进入时 index=5。两条边合成一条后，
            // 先在新块用 φ 选 2 或 5，再把选中的值作为循环头唯一的外部输入。
            // 下文统一用 φ([值, 前驱块], ...)，和 .ll 里方括号的次序一样：
            //   原循环头：index = φ([2, 甲], [5, 乙], [next, 回边起点])
            //   新前置块：start = φ([2, 甲], [5, 乙])
            //   新循环头：index = φ([start, 前置块], [next, 回边起点])
            // 只有一个入口前驱时，start 就是原来的值。每条 φ 的标签始终对应改图后的直接前驱。
            for (Instruction* instruction : loop.header->insts)
            {
                if (instruction->opcode != Operator::PHI) break;
                PhiInst* headerMerge = static_cast<PhiInst*>(instruction);
                PhiInst* entryMerge  = nullptr;
                if (loop.entries.size() > 1)
                {
                    entryMerge = new PhiInst(headerMerge->dt, getRegOperand(function.getNewRegId()));
                    preheader->insertBack(entryMerge);
                }
                Operand* initial = nullptr;
                for (Block* entry : loop.entries)
                {
                    Operand* predecessor = getLabelOperand(entry->blockId);
                    initial              = headerMerge->incomingVals.at(predecessor);
                    headerMerge->incomingVals.erase(predecessor);
                    if (entryMerge) entryMerge->addIncoming(initial, predecessor);
                }
                headerMerge->addIncoming(entryMerge ? entryMerge->res : initial, newLabel);
            }
            preheader->insertBack(new BrUncondInst(headerLabel));
            return preheader;
        }

        // 复制一条“只计算数值或地址”的指令，用新的寄存器名接收结果。
        // 复制的用途只有两个：在循环外算第一轮的判断，以及准备受这个判断保护的输入。
        // 访存、调用和跳转都由专门的步骤处理，避免把一次真实的动作变成两次。
        Instruction* copyCalculation(Instruction* instruction, Operand* result)
        {
            switch (instruction->opcode)
            {
                case Operator::ICMP:
                {
                    const IcmpInst& comparison = *static_cast<IcmpInst*>(instruction);
                    return new IcmpInst(comparison.dt, comparison.cond, comparison.lhs, comparison.rhs, result);
                }
                case Operator::FCMP:
                {
                    const FcmpInst& comparison = *static_cast<FcmpInst*>(instruction);
                    return new FcmpInst(comparison.dt, comparison.cond, comparison.lhs, comparison.rhs, result);
                }
                case Operator::GETELEMENTPTR:
                {
                    const GEPInst& address = *static_cast<GEPInst*>(instruction);
                    return new GEPInst(
                        address.dt, address.idxType, address.basePtr, result, address.dims, address.idxs);
                }
                case Operator::ZEXT:
                {
                    const ZextInst& extension = *static_cast<ZextInst*>(instruction);
                    return new ZextInst(extension.from, extension.to, extension.src, result);
                }
                case Operator::FPTOSI: return new FP2SIInst(static_cast<FP2SIInst*>(instruction)->src, result);
                case Operator::SITOFP: return new SI2FPInst(static_cast<SI2FPInst*>(instruction)->src, result);
                default:
                {
                    ASSERT(isArithmetic(instruction->opcode));
                    const ArithmeticInst& calculation = *static_cast<ArithmeticInst*>(instruction);
                    return new ArithmeticInst(
                        calculation.opcode, calculation.dt, calculation.lhs, calculation.rhs, result);
                }
            }
        }

        // 入口保护（entry guard）：先试算初始条件，只有原本会进入循环体才做受保护的工作。
        //
        //   before 前置块：0 < limit ? ──是──→ work 工作块：调用、写、读
        //                │                                 │
        //                └──────否──────→ join 汇合块 ←────┘
        //                                     ↓
        //                           原循环头：round < limit ? ←── 回边
        //
        // 为什么还要保留原判断？前置块只管“第一次进不进”，以后 round 变了，仍要每轮判断。
        // 两路都经原循环头，原来从循环头去出口的边也留着，出口处的 φ 可以照旧选值。
        // 以 stableMemory 的 -O1 输出为例，观察 br 跳向哪里：工作块虽打印在 ret 后面，
        // 真正的第一轮是先经过它，再去循环头；回边直达循环头，绕过工作块。
        class EntryGuard
        {
            Function&                              function;
            Block&                                 before;
            Block&                                 work;
            Block&                                 join;
            // 复制一串计算时，后一句应读前一句的新结果。表里只放发生变化的名字；
            // 例如循环外定义的 limit 可以原样使用。append 依次改写每条新指令的输入。
            std::unordered_map<Operand*, Operand*> newNames;

            Operand* renamed(Operand* original) const
            {
                const std::unordered_map<Operand*, Operand*>::const_iterator found = newNames.find(original);
                return found == newNames.end() ? original : found->second;
            }

            void append(Block& destination, Instruction* instruction)
            {
                forEachUse(instruction, [&](Operand*& input) -> void { input = renamed(input); });
                destination.insertBack(instruction);
            }

            void duplicateCalculation(Block& destination, Instruction* original)
            {
                Operand* fresh = getRegOperand(function.getNewRegId());
                append(destination, copyCalculation(original, fresh));
                newNames.emplace(resultOf(original), fresh);
            }

          public:
            EntryGuard(Function& function, Block& preheader, Block& header, const Block& body)
                : function(function), before(preheader), work(*function.createBlock()), join(*function.createBlock())
            {
                // 原先的“跳到循环头”交给汇合块。对于 round = φ([0, before], [next, 回边起点])，做两件事：
                // ① 临时记 newNames[round] = 0，复制 round < limit 得到 0 < limit。
                //    此时循环头还没执行，只有初值可用。复制比较指令也会为比较结果登记一个新名字。
                // ② 原 φ 改为 φ([0, join], [next, 回边起点])，让原循环仍从 0 开始、下一轮仍取 next。
                join.insertBack(before.insts.back());
                before.insts.pop_back();
                Operand* oldLabel  = getLabelOperand(before.blockId);
                Operand* joinLabel = getLabelOperand(join.blockId);
                for (Instruction* instruction : header.insts)
                {
                    if (instruction->isTerminator()) break;
                    if (instruction->opcode == Operator::PHI)
                    {
                        PhiInst* merge   = static_cast<PhiInst*>(instruction);
                        Operand* initial = merge->incomingVals.at(oldLabel);
                        newNames.emplace(merge->res, initial);
                        merge->incomingVals.erase(oldLabel);
                        merge->addIncoming(initial, joinLabel);
                    }
                    else
                        duplicateCalculation(before, instruction);
                }
                // 判断的假分支也可能通向循环体。沿用原方向，只把“进循环”改接 work，“跳过”改接 join。
                const BrCondInst& branch      = *static_cast<BrCondInst*>(header.insts.back());
                const bool        enterOnTrue = labelNumber(branch.trueTar) == body.blockId;
                Operand*          workLabel   = getLabelOperand(work.blockId);
                before.insertBack(new BrCondInst(
                    renamed(branch.cond), enterOnTrue ? workLabel : joinLabel, enterOnTrue ? joinLabel : workLabel));
                // “round 暂取 0”只为试算第一轮服务。接下来这张表改为记录 work 内部的改名。
                newNames.clear();
            }

            void move(Instruction* instruction)
            {
                if (isScalarOperation(instruction))
                {
                    // 为受保护的读取准备地址或实参。原地的计算可能还有别的读者，
                    // 所以只在工作块复制所需部分；无人使用的原件由最后的删除步骤回收。
                    duplicateCalculation(work, instruction);
                    return;
                }
                if (instruction->opcode == Operator::STORE)
                {
                    // 写指令本身没有结果。append 会把它读取的 weight 换成工作块里刚算出的新名字。
                    append(work, instruction);
                    return;
                }

                // 工作块内的读取和调用换用新名字。原名字交给汇合处的 φ，
                // 这样后面的使用点无须修改。跳过循环时没有读者，零只是该边的占位值。
                //   work: fresh = twiceAt(values, position); saved[0] = fresh;
                //   join: weight = φ([0, before], [fresh, work])
                // 从 before 直接到 join 时，fresh 沿这条路没有定义，故不能直接在循环体里用 fresh。
                // 占位的 0 只参与选值，并没有写入 saved[0]；零轮时 saved 保留的是程序自己的初值。
                Operand* original = resultOf(instruction);
                Operand* fresh    = getRegOperand(function.getNewRegId());
                DataType type;
                if (instruction->opcode == Operator::LOAD)
                {
                    LoadInst* load = static_cast<LoadInst*>(instruction);
                    type           = load->dt;
                    load->res      = fresh;
                }
                else
                {
                    CallInst* call = static_cast<CallInst*>(instruction);
                    type           = call->retType;
                    call->res      = fresh;
                }
                append(work, instruction);
                newNames.emplace(original, fresh);
                PhiInst* merge = new PhiInst(type, original);
                Operand* zero =
                    type == DataType::F32 ? static_cast<Operand*>(getImmeF32Operand(0)) : getImmeI32Operand(0);
                merge->addIncoming(zero, getLabelOperand(before.blockId));
                merge->addIncoming(fresh, getLabelOperand(work.blockId));
                join.insertFront(merge);
            }

            void finish() { work.insertBack(new BrUncondInst(getLabelOperand(join.blockId))); }
        };

        class LoopMotion
        {
            const Analysis::NaturalLoop&                     loop;
            // memoryOperations 按“指令”查内存检查结果；availability 按“结果名字”查最早可用位置。
            // 例如 store 有动作却没有结果名，所以它可以出现在前一张表及 ordered 中，而没有后一张表项。
            const Analysis::MemoryEffects::MovableOperations memoryOperations;
            std::unordered_map<Operand*, Placement>          availability;
            std::vector<Movement>                            ordered;
            Block*                                           firstBody = nullptr;

            // 先假设循环内定义的值都随轮次变化。按定义在先、使用在后的顺序扫描，
            // 一旦发现某个值能提前计算，它的使用者就可以继续往前移。
            // 两个输入要同时就绪，所以取二者“较晚”的位置。
            Placement earliestPlacement(Instruction* instruction, Placement guaranteed) const
            {
                // guaranteed 表示“到了哪一步，原程序就保证会执行本条指令”。允许推测执行的操作
                // 可以比它更早；需要原执行条件的操作（如整数除法、未知下标的读）从它起算。
                Placement placement = Placement::BeforeTest;
                if (isScalarOperation(instruction))
                {
                    // 只为真正的访存或调用准备依赖，稍后再反向挑选需要的算式。
                    if (instruction->opcode == Operator::DIV || instruction->opcode == Operator::MOD ||
                        instruction->opcode == Operator::FPTOSI)
                        placement = guaranteed;
                }
                else
                {
                    const Analysis::MemoryEffects::MovableOperations::const_iterator candidate =
                        memoryOperations.find(instruction);
                    if (candidate == memoryOperations.end()) return Placement::InLoop;
                    if (candidate->second == Analysis::MemoryEffects::Execution::OriginalPath) placement = guaranteed;
                }
                // 以 saved[0] = weight 为例：store 本身需要 OnEntry，weight 在 OnEntry 就绪，
                // 地址更早，在 BeforeTest 就绪，三者取最晚仍是 OnEntry。若改成写入每轮变化的 round，
                // max(OnEntry, InLoop) = InLoop：即使独占这一格，写入动作也得每轮保留。
                forEachUse(instruction, [&](Operand* input) -> void {
                    const std::unordered_map<Operand*, Placement>::const_iterator found = availability.find(input);
                    if (found != availability.end()) placement = std::max(placement, found->second);
                });
                return placement;
            }

            // 第一次进入某块时，按顺序看它的指令。读写冲突已由内存分析排除，
            // 所以写局部数组后仍能外提对另一个独立数组的读。留在原处的调用却可能
            // 一直等待输入，排在它之后的危险读取就要保留原来的执行条件。
            bool examine(Block& block, Placement guaranteed)
            {
                // 每次都记录可移动的候选；只有处理循环头的 locateBody 还关心返回值：
                // 把能移动的指令抽走后，剩下的判断能否用 copyCalculation 在入口再算一次？
                bool repeatableTest = true;
                for (Instruction* instruction : block.insts)
                {
                    // φ 本来就靠不同前驱选值，尤其会从回边取得下一轮的新值。这里让它继续留在循环内。
                    if (instruction->opcode == Operator::PHI || instruction->isTerminator()) continue;
                    const Placement placement = earliestPlacement(instruction, guaranteed);
                    if (placement != Placement::InLoop)
                    {
                        ordered.push_back({instruction, placement});
                        if (Operand* result = resultOf(instruction)) availability[result] = placement;
                    }
                    else if (!isScalarOperation(instruction))
                    {
                        repeatableTest = false;
                        if (instruction->opcode == Operator::CALL) guaranteed = Placement::InLoop;
                    }
                }
                return repeatableTest;
            }

            // 找出“只要进入第一轮就一定经过”的块。例如下图的 meet 符合，left、right 各自都不符合。
            //
            //            ┌→ left  ─┐
            //   body ────┤         ├→ meet → 更新计数 → 回到循环头
            //            └→ right ─┘
            //
            // 第一轮会走到某条回边、提前退出，或者进入可能无限执行的内层循环或调用。
            // 在支配树上，这些路径终点的公共祖先就是各条路都经过的块。
            // 试在 body 的开头加上 if (stop) break; 此时 body 自己就能走向出口，
            // 于是 meet 也失去了“第一轮必经”的资格。可对照 tests/lab4_test.py 的 early exit before access。
            std::unordered_set<size_t> mandatoryBlocks(const Analysis::DominanceInformation& dominance) const
            {
                const std::vector<int>&    parents = dominance.getImmediateDominators();
                size_t                     common  = loop.latches.front()->blockId;
                std::unordered_set<size_t> remaining;
                for (Block* member : loop.members) remaining.insert(member->blockId);
                for (Block* member : loop.members)
                {
                    remaining.erase(member->blockId);
                    if (member == loop.header) continue;  // 入口判断的退出边由 EntryGuard 负责。

                    // 逆后序里，跳出未处理集合的边要么离开循环，要么回到已见过的块。
                    // 后者也覆盖嵌套循环的回边，因此不会把内层循环之后的操作抢到它前面。
                    bool boundary = false;
                    forEachTarget(member->insts.back(), [&](Operand* target) -> void {
                        if (!remaining.count(labelNumber(target))) boundary = true;
                    });
                    // 某些调用即使只读，也可能一直不返回。把调用所在块也当作一个可能的终点，
                    // 避免假定其后继一定能执行。同一块内的先后次序则由 examine 逐条处理。
                    for (Instruction* instruction : member->insts)
                    {
                        if (instruction->opcode != Operator::CALL) continue;
                        const Analysis::MemoryEffects::MovableOperations::const_iterator candidate =
                            memoryOperations.find(instruction);
                        if (candidate == memoryOperations.end() ||
                            candidate->second == Analysis::MemoryEffects::Execution::OriginalPath)
                            boundary = true;
                    }
                    if (!boundary) continue;

                    // 每增加一个终点，就把共同祖先往上移到也能覆盖它的位置。
                    // 整个过程中只会上移，走过的父子边合计至多为树的高度。
                    // stableMemory 中 common 起初是更新 round 的块。遇到含 twiceAt 的块时，
                    // 该调用需要原执行条件，所以这个块也是终点。沿父指针退一步，就退到调用所在块。
                    while (!dominance.dominates(common, member->blockId)) common = static_cast<size_t>(parents[common]);
                }
                std::unordered_set<size_t> mandatory;
                // common 及它的祖先都支配这些终点。只收本轮的循环体部分，循环头由 locateBody 单独看。
                while (common != loop.header->blockId)
                {
                    mandatory.insert(common);
                    common = static_cast<size_t>(parents[common]);
                }
                return mandatory;
            }

            Placement locateBody()
            {
                // 从外部进来，即使循环跑零轮也会先执行一次循环头，故用 BeforeTest 扫描头本身。
                // 仅当循环头剩下 φ、普通计算与跳转时，才可在入口重算第一次判断。
                // 例如 while (getint()) 的条件每次都会读输入，必须保留原来的调用次数。
                if (!examine(*loop.header, Placement::BeforeTest)) return Placement::InLoop;
                Instruction* terminator      = loop.header->insts.back();
                size_t       internalTargets = 0;
                forEachTarget(terminator, [&](Operand* target) -> void {
                    for (Block* member : loop.members)
                    {
                        if (member->blockId != labelNumber(target)) continue;
                        ++internalTargets;
                        firstBody = member;
                    }
                });
                // internalTargets 数的是“循环头有几条边指向循环内部”。无条件进入或两条边都进入时，
                // 必经块的动作可以直接提前。条件跳转只有一条边进入时，firstBody 记住它的目标，
                // 交给 EntryGuard 判断该走真分支还是假分支。这里决定的是需要原执行条件的操作。
                if (internalTargets == 0) return Placement::InLoop;
                if (internalTargets == 2 || terminator->opcode == Operator::BR_UNCOND) return Placement::BeforeTest;
                return Placement::OnEntry;
            }

            // 从要外提的真实访存和调用倒着走，标出它们需要的地址计算、下标和实参。
            // 未参与这条依赖链的独立算术保持原位。先完成选择再动指令，分析时看到的始终
            // 是完整的旧循环，不会因为扫描顺序而漏掉循环末尾的一次写入。
            void selectDependencies()
            {
                // 正向得到的 ordered 回答“能提前什么”，这里反向问“实际需要什么”。
                // 用 C 表示：k = position + 1; p = &a[k]; x = *p; 看到读就把 p 放进 required；
                // 再看 p 时加入 k，再看 k 时加入 position。于是算地址用到的两步都跟着读一起走。
                std::unordered_set<Operand*> required;
                for (std::vector<Movement>::reverse_iterator position = ordered.rbegin(); position != ordered.rend();
                    ++position)
                {
                    Instruction* instruction = position->instruction;
                    if (isScalarOperation(instruction) && !required.count(resultOf(instruction)))
                    {
                        position->placement = Placement::InLoop;
                        continue;
                    }
                    forEachUse(instruction, [&](Operand* value) -> void { required.insert(value); });
                }
            }

          public:
            LoopMotion(const Analysis::NaturalLoop& loop, const Analysis::MemoryEffects& effects)
                : loop(loop), memoryOperations(effects.findMovableOperations(loop))
            {}

            void run(Function& function, const Analysis::DominanceInformation& dominance)
            {
                // changingMemory 的读写互相影响，连一个候选也没有，分析到这里就结束。
                // stableMemory 的三条候选都要保留执行条件。下面检查它们的输入和执行路径。
                if (memoryOperations.empty() || loop.entries.empty()) return;
                // ① 先给循环内每个定义标 InLoop。没在表里的常数、函数参数、循环外定义已在入口可用。
                // 先填完整张表，才能把“稍后才扫描到的循环内定义”和“循环外的值”区分开。
                for (Block* block : loop.members)
                    for (Instruction* instruction : block->insts)
                        if (Operand* result = resultOf(instruction)) availability.emplace(result, Placement::InLoop);

                // ② 决定执行条件，再检查每条指令的输入，最后沿着依赖反向挑出需要同行的算式。
                // 对 stableMemory，第一轮必经调用所在的循环体块。逐项跟踪得到：
                //   &values[position]                     BeforeTest  算地址本身没有读取元素
                //   twiceAt、写 saved[0]、读 values[...]  OnEntry     第一轮进入时按原顺序执行
                //   sum 的两次加法、round 的更新          InLoop      输入来自循环头 φ，随轮次变化
                const Placement                  bodyPlacement = locateBody();
                const std::unordered_set<size_t> mandatory     = mandatoryBlocks(dominance);
                for (Block* block : loop.members)
                    if (block != loop.header)
                        examine(*block, mandatory.count(block->blockId) ? bodyPlacement : Placement::InLoop);
                selectDependencies();

                // ③ 依次分组，保留各组内的先后顺序。detached 只记要从旧块摘掉的原件：
                // 判断前的指令直接移走；受保护的访存和调用也移走，但受保护的标量计算由 move 复制。
                // 例见 tests/lab4_test.py 的 guarded dependencies：读 indices[position] 得到 selected，
                // 才能算 &values[selected]。这个地址在 work 中有一份副本，原件留给循环内其他可能的使用点。
                std::vector<Instruction*>        beforeTest;
                std::vector<Instruction*>        onEntry;
                std::unordered_set<Instruction*> detached;
                for (const Movement& movement : ordered)
                {
                    if (movement.placement == Placement::InLoop) continue;
                    if (movement.placement == Placement::BeforeTest)
                        beforeTest.push_back(movement.instruction);
                    else
                        onEntry.push_back(movement.instruction);
                    if (movement.placement == Placement::BeforeTest || !isScalarOperation(movement.instruction))
                        detached.insert(movement.instruction);
                }
                if (detached.empty()) return;
                for (Block* block : loop.members)
                {
                    // 这里是移动而非销毁：指令的所有权将交给前置块或工作块。
                    std::deque<Instruction*>& instructions = block->insts;
                    instructions.erase(
                        std::remove_if(instructions.begin(),
                            instructions.end(),
                            [&](Instruction* instruction) -> bool { return detached.count(instruction) != 0; }),
                        instructions.end());
                }
                // ④ 先把可直接执行的组插到前置块最后的跳转之前。只有第二组非空时才需要新分支。
                Block* preheader = preparePreheader(function, loop);
                preheader->insts.insert(preheader->insts.end() - 1, beforeTest.begin(), beforeTest.end());
                if (onEntry.empty()) return;
                EntryGuard guard(function, *preheader, *loop.header, *firstBody);
                for (Instruction* instruction : onEntry) guard.move(instruction);
                guard.finish();
            }
        };
    }  // namespace

    void LoopInvariantCodeMotionPass::runOnFunction(Function& function)
    {
        const std::vector<Analysis::NaturalLoop> loops             = Analysis::findNaturalLoops(function);
        const size_t                             initialBlockCount = function.blocks.size();
        const Analysis::DominanceInformation&    dominance =
            *Analysis::analysisManager.get<Analysis::DominanceInformation>(function);

        // 从最外层开始：对两层循环都稳定的读取可以一次移到最外层。
        // 新建的入口块都在当前循环之外，尚未处理的内层循环仍具有原来的成员和入口。
        for (std::vector<Analysis::NaturalLoop>::const_reverse_iterator position = loops.rbegin();
            position != loops.rend();
            ++position)
            LoopMotion(*position, memoryEffects).run(function, dominance);
        // 本遍历改跳转时总会新建块。块数改变就丢弃旧图和支配关系，让下一遍强度削弱重新找回边。
        if (function.blocks.size() != initialBlockCount) Analysis::analysisManager.invalidate(function);
    }
}  // namespace ME
