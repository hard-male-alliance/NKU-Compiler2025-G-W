#include <middleend/pass/loop_invariant_code_motion.h>
#include <middleend/pass/analysis/dominance_information.h>
#include <middleend/pass/instruction_operands.h>
#include <algorithm>
#include <unordered_set>

namespace ME
{
    namespace
    {
        // 以 while (index < count) { sum += read(table, position); index++; } 为例。
        // 想把 read 移到循环外，要分别回答：
        //   ① table、position 每一轮都是同一个输入吗？              —— 看寄存器的定义。
        //   ② 函数读到的内容每一轮都相同吗？有没有输出等副作用？    —— 看内存和调用摘要。
        //   ③ 如果第一轮都进不去，可以执行 read 吗？               —— 看下面的放置位置。
        // 特别是 count == 0 时，position 即使越界，原程序也根本不会读取它。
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

        // 零次循环的处理：先试算初始条件，只有原本会进入循环体才做受保护的工作。
        //
        //   前置块（初始条件） ──是──→ 工作块（访存、调用）
        //          │                          │
        //          └──────否──────→ 汇合块 ←──┘
        //                              ↓
        //                            循环头 ←── 回边
        //
        // 两路都经原来的循环头，出口及它后面的所有 φ 仍然使用原来的前驱标签。
        class EntryGuard
        {
            Function&                              function;
            Block&                                 before;
            Block&                                 work;
            Block&                                 join;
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
                // 原先的“跳到循环头”交给汇合块。初次判断使用入口值，例如 i 从 3 起步，
                // 把循环头的 i < count 复制成 3 < count，绝不能在此引用尚未执行的循环头。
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
                const BrCondInst& branch      = *static_cast<BrCondInst*>(header.insts.back());
                const bool        enterOnTrue = labelNumber(branch.trueTar) == body.blockId;
                Operand*          workLabel   = getLabelOperand(work.blockId);
                before.insertBack(new BrCondInst(
                    renamed(branch.cond), enterOnTrue ? workLabel : joinLabel, enterOnTrue ? joinLabel : workLabel));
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
                    append(work, instruction);
                    return;
                }

                // 工作块内的读取和调用换用新名字。原名字交给汇合处的 φ，
                // 这样后面的使用点无须修改。跳过循环时没有读者，零只是该边的占位值。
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
            const Analysis::MemoryEffects::MovableOperations memoryOperations;
            std::unordered_map<Operand*, Placement>          availability;
            std::vector<Movement>                            ordered;
            Block*                                           firstBody = nullptr;

            // 先假设循环内定义的值都随轮次变化。按定义在先、使用在后的顺序扫描，
            // 一旦发现某个值能提前计算，它的使用者就可以继续往前移。
            // 两个输入要同时就绪，所以取二者“较晚”的位置。
            Placement earliestPlacement(Instruction* instruction, Placement guaranteed) const
            {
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
                bool repeatableTest = true;
                for (Instruction* instruction : block.insts)
                {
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

            // 找出“只要进入第一轮就一定经过”的块。例如下图的 join 符合，left、right 各自都不符合。
            //
            //            ┌→ left  ─┐
            //   body ────┤         ├→ join → 更新计数 → 回到循环头
            //            └→ right ─┘
            //
            // 第一轮会走到某条回边、提前退出，或者进入可能无限执行的内层循环或调用。
            // 在支配树上，这些路径终点的公共祖先就是各条路都经过的块。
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
                    while (!dominance.dominates(common, member->blockId)) common = static_cast<size_t>(parents[common]);
                }
                std::unordered_set<size_t> mandatory;
                while (common != loop.header->blockId)
                {
                    mandatory.insert(common);
                    common = static_cast<size_t>(parents[common]);
                }
                return mandatory;
            }

            Placement locateBody()
            {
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
                // 两条边都进入循环时，只有汇合后的必经块可以直接提前。
                if (internalTargets == 0) return Placement::InLoop;
                if (internalTargets == 2 || terminator->opcode == Operator::BR_UNCOND) return Placement::BeforeTest;
                return Placement::OnEntry;
            }

            // 从要外提的真实访存和调用倒着走，标出它们需要的地址计算、下标和实参。
            // 未参与这条依赖链的独立算术保持原位。先完成选择再动指令，分析时看到的始终
            // 是完整的旧循环，不会因为扫描顺序而漏掉循环末尾的一次写入。
            void selectDependencies()
            {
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
                if (memoryOperations.empty() || loop.entries.empty()) return;
                for (Block* block : loop.members)
                    for (Instruction* instruction : block->insts)
                        if (Operand* result = resultOf(instruction)) availability.emplace(result, Placement::InLoop);

                const Placement                  bodyPlacement = locateBody();
                const std::unordered_set<size_t> mandatory     = mandatoryBlocks(dominance);
                for (Block* block : loop.members)
                    if (block != loop.header)
                        examine(*block, mandatory.count(block->blockId) ? bodyPlacement : Placement::InLoop);
                selectDependencies();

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
        if (function.blocks.size() != initialBlockCount) Analysis::analysisManager.invalidate(function);
    }
}  // namespace ME
