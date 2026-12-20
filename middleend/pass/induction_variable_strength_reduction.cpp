#include <middleend/pass/induction_variable_strength_reduction.h>
#include <middleend/pass/analysis/dominance_information.h>
#include <middleend/pass/analysis/natural_loop.h>
#include <middleend/pass/instruction_operands.h>
#include <algorithm>
#include <deque>
#include <unordered_map>
#include <utility>
#include <vector>

namespace ME
{
    namespace
    {
        // 以初值 i = 3、更新 i = i + 2 和下标 7 * i + 1 为例：
        //
        //     第几轮       0     1     2     3
        //     i           3     5     7     9       每轮加 2
        //     7 * i + 1  22    36    50    64       每轮加 14
        //
        // “下一轮的值 - 这一轮的值”叫差分（finite difference）。
        // 计算 (7 * (i + 2) + 1) - (7 * i + 1)，含 i 的项和偏移量 1 都抵消，只剩 14。
        // 因此只需在进入循环时算一次 22，之后每次绕回来加 14 即可。
        // 原来的 i 仍然负责循环判断；这个例子只改下标，循环执行次数也就保持原样。
        //
        // 读下面的实现时，可以对照这三行中间代码。方括号中的第二项是出发的块：
        //   循环头：position = phi [22, 入口], [nextPosition, 回边起点]
        //   循环体：读取 array[position]，原先这里要做一次乘法和一次加法
        //   回边起点：nextPosition = position + 14，然后跳回循环头

        struct Definition
        {
            Block*       block       = nullptr;
            Instruction* instruction = nullptr;
            size_t       useCount    = 0;
        };

        // 静态单赋值（static single assignment）中，每个寄存器只有一条定义指令。
        // 用寄存器编号直接查到这条指令，就能从循环头追到“是谁给下一轮算出了 i”。
        // 一整个函数共用一张表；内层循环生成的指令也要登记，外层才能继续分析它。
        class FunctionValues
        {
            Function&               function;
            std::vector<Definition> definitions;
            Replacements            trivialProducts;

          public:
            explicit FunctionValues(Function& function) : function(function), definitions(function.getMaxReg() + 1)
            {
                for (const std::pair<const size_t, Block*>& entry : function.blocks)
                    for (Instruction* instruction : entry.second->insts) record(entry.second, instruction);
            }

            const Definition& lookup(Operand* value) const { return definitions[value->getRegNum()]; }

            void replaceProduct(Operand* result, Operand* replacement) { trivialProducts.add(result, replacement); }
            void applyReplacements() { trivialProducts.apply(function); }

            Operand* newRegister()
            {
                Operand* result = getRegOperand(function.getNewRegId());
                definitions.resize(result->getRegNum() + 1);
                return result;
            }

            void moveBeforeTerminator(Block* destination, Instruction* instruction)
            {
                destination->insts.insert(destination->insts.end() - 1, instruction);
                // 同一条指令换了位置，寄存器名、输入和使用次数仍是原来的。
                definitions[resultOf(instruction)->getRegNum()].block = destination;
            }

            void record(Block* block, Instruction* instruction)
            {
                Operand* result = resultOf(instruction);
                if (result)
                {
                    Definition& definition = definitions[result->getRegNum()];
                    definition.block       = block;
                    definition.instruction = instruction;
                }
                forEachUse(instruction, [this](Operand* input) -> void {
                    if (input->getType() == OperandType::REG) ++definitions[input->getRegNum()].useCount;
                });
            }

            void removeUses(Instruction* instruction)
            {
                forEachUse(instruction, [this](Operand* input) -> void {
                    if (input->getType() == OperandType::REG) --definitions[input->getRegNum()].useCount;
                });
            }

            // 只为递推式生成普通的 32 位整数加、减、乘。它们没有副作用，即使循环一次
            // 也不执行，提前算出初值和差分也安全。浮点数逐次舍入，不能照搬这个等式。
            Operand* calculate(Block* block, Operator operation, Operand* left, Operand* right)
            {
                if (left->getType() == OperandType::IMMEI32 && right->getType() == OperandType::IMMEI32)
                {
                    // 两个常量直接算出结果，遵循目标机的整数回绕规则。
                    const int first  = static_cast<ImmeI32Operand*>(left)->value;
                    const int second = static_cast<ImmeI32Operand*>(right)->value;
                    return getImmeI32Operand(calculateInteger(operation, first, second));
                }

                // 步长为 1、从 0 开始遍历数组最常见：0 * 列数和 1 * 列数都无需发出指令。
                Operand* zero = getImmeI32Operand(0);
                if (operation == Operator::MUL)
                {
                    if (left == zero || right == zero) return zero;
                    if (left == getImmeI32Operand(1)) return right;
                    if (right == getImmeI32Operand(1)) return left;
                }
                else
                {
                    if (right == zero) return left;
                    if (operation == Operator::ADD && left == zero) return right;
                }

                Operand*        result      = newRegister();
                ArithmeticInst* calculation = new ArithmeticInst(operation, DataType::I32, left, right, result);
                // 跳转必须是块的最后一条指令。把运算插在它的前面，离开这个块时结果就绪。
                block->insts.insert(block->insts.end() - 1, calculation);
                record(block, calculation);
                return result;
            }
        };

        // 一条更新路径的步长可以由多项组成。例如 i = i - 2 + stride 的步长是 -2 + stride。
        struct Adjustment
        {
            Operand* amount;
            bool     subtract;
        };

        struct UpdatePath
        {
            Operand*                label;
            std::vector<Adjustment> adjustments{};
        };

        // continue 可以产生多条回边（back edge），每条回边各有一个更新。
        // 若 if/else 在回到循环头前已经汇合，同一条回边还会包含多种更新路径。
        struct Update
        {
            Block*                  join = nullptr;
            std::vector<UpdatePath> paths;
        };

        // 每个对象记录一条递推关系（recurrence）。链首来自循环头的合流指令（Phi），
        // 后面的表达式由前一项算出：例如 i → 7 * i → 7 * i + 1。多条链可以共享前缀。
        // 若每轮只有一种更新，变量就像等差数列一样变化；多种更新时，各路径分别计算差分。
        struct Progression
        {
            Operand*              result;
            Progression*          previous    = nullptr;
            ArithmeticInst*       calculation = nullptr;
            std::vector<Update>   updates{};  // 只有基本归纳变量需要从原回边读取步长。
            const Update*         currentUpdate = nullptr;
            std::vector<Operand*> differences{};      // 当前回边上，每条路径分别保存一个差分。
            bool                  selected  = false;  // 为这一项生成新的循环头合流指令。
            bool                  needed    = false;  // 这一项参与某个选中项的初值或差分计算。
            PhiInst*              merge     = nullptr;
            Operand*              edgeValue = nullptr;  // 当前入口边上的初值。
        };

        class LoopReduction
        {
            enum class InputPlacement
            {
                Candidate,
                Required
            };

            const Analysis::NaturalLoop&                 loop;
            const Analysis::DominanceInformation&        dominance;
            FunctionValues&                              values;
            Block*                                       beforeLoop;
            std::unordered_map<Operand*, Progression>    progressions;
            std::vector<Progression*>                    ordered;
            std::vector<ArithmeticInst*>                 calculations;
            std::unordered_map<Operand*, InputPlacement> movableInputs;

            // 同一批记录有两种读法：按寄存器查找输入，或沿依赖顺序逐项求值。
            // 哈希表扩容时，元素本身的地址仍然有效，所以顺序表只需保存指针。
            void append(Progression term)
            {
                Operand*     result = term.result;
                Progression& stored = progressions.emplace(result, std::move(term)).first->second;
                ordered.push_back(&stored);
            }

            // 常量和参数可直接用。其他值要么能随着递推式一起搬到循环前面，要么它的
            // 定义块严格支配循环头，即每次进入循环之前都要经过它。
            bool availableBeforeLoop(Operand* value) const
            {
                if (value->getType() != OperandType::REG || movableInputs.count(value)) return true;
                const Block* block = values.lookup(value).block;
                return !block || (block != loop.header && dominance.dominates(block->blockId, loop.header->blockId));
            }

            // 把 index * (scale + 1) 中的 scale + 1 也视为固定系数。先只做记号：
            // 能提前算和实际需要提前算是两件事。限制在 32 位加减乘，因此不会把除零、
            // 越界访问或函数调用提前到原来完全不执行循环体的路径上。
            void collectCalculations()
            {
                for (Block* block : loop.members)
                {
                    for (Instruction* instruction : block->insts)
                    {
                        if (instruction->opcode != Operator::ADD && instruction->opcode != Operator::SUB &&
                            instruction->opcode != Operator::MUL)
                            continue;
                        ArithmeticInst* calculation = static_cast<ArithmeticInst*>(instruction);
                        if (calculation->dt != DataType::I32) continue;
                        calculations.push_back(calculation);
                        if (availableBeforeLoop(calculation->lhs) && availableBeforeLoop(calculation->rhs))
                            movableInputs.emplace(calculation->res, InputPlacement::Candidate);
                    }
                }
            }

            void requireInput(Operand* input)
            {
                std::unordered_map<Operand*, InputPlacement>::iterator match = movableInputs.find(input);
                if (match != movableInputs.end()) match->second = InputPlacement::Required;
            }

            bool requiredInput(Operand* input) const
            {
                std::unordered_map<Operand*, InputPlacement>::const_iterator match = movableInputs.find(input);
                return match != movableInputs.end() && match->second == InputPlacement::Required;
            }

            void prepareInputs()
            {
                if (movableInputs.empty()) return;
                // 只从已选递推式的系数、偏移和步长往回追。比如 (scale + 1) * 2
                // 要先标记乘法，再找到它依赖的加法，实际搬动时则先搬加法后搬乘法。
                for (Progression* term : ordered)
                {
                    if (!term->needed) continue;
                    if (term->previous)
                    {
                        requireInput(term->calculation->lhs);
                        requireInput(term->calculation->rhs);
                    }
                    for (const Update& update : term->updates)
                        for (const UpdatePath& path : update.paths)
                            for (const Adjustment& adjustment : path.adjustments) requireInput(adjustment.amount);
                }
                for (std::vector<ArithmeticInst*>::reverse_iterator position = calculations.rbegin();
                    position != calculations.rend();
                    ++position)
                {
                    ArithmeticInst* calculation = *position;
                    if (!requiredInput(calculation->res)) continue;
                    requireInput(calculation->lhs);
                    requireInput(calculation->rhs);
                }
                // 转交指令的所有权，而不是删除原件再复制；原来的步长更新也能共享结果。
                for (Block* block : loop.members)
                {
                    std::deque<Instruction*>&          instructions = block->insts;
                    std::deque<Instruction*>::iterator remaining    = std::remove_if(
                        instructions.begin(), instructions.end(), [this](Instruction* instruction) -> bool {
                            if (!requiredInput(resultOf(instruction))) return false;
                            values.moveBeforeTerminator(beforeLoop, instruction);
                            return true;
                        });
                    instructions.erase(remaining, instructions.end());
                }
            }

            // 第一步：认出基本归纳变量（basic induction variable）。从更新结果往回拆，
            // 例如 (i + stride) + 1 剥去 1 后得到 i + stride，再剥去 stride 恰好回到 i。
            // 每层只允许 x + c、c + x 或 x - c，其中 c 是固定值。c - x 会把 x 的
            // 系数变成 -1，i + i 的步长随 i 改变，因此二者都无法这样处理。
            bool collectPath(Update& update, Operand* label, Operand* value, Operand* original)
            {
                UpdatePath path{label};
                while (value != original)
                {
                    if (value->getType() != OperandType::REG) return false;
                    Instruction* instruction = values.lookup(value).instruction;
                    if (!instruction || (instruction->opcode != Operator::ADD && instruction->opcode != Operator::SUB))
                        return false;
                    ArithmeticInst* arithmetic = static_cast<ArithmeticInst*>(instruction);
                    value                      = arithmetic->lhs;
                    Operand* amount            = arithmetic->rhs;
                    if (instruction->opcode == Operator::ADD && availableBeforeLoop(value)) std::swap(value, amount);
                    if (!availableBeforeLoop(amount)) return false;
                    path.adjustments.push_back({amount, instruction->opcode == Operator::SUB});
                }
                // i 原样回到循环头时，调整项为空，差分自然是 0。
                update.paths.push_back(std::move(path));
                return true;
            }

            void inspectMerge(PhiInst* merge)
            {
                if (merge->dt != DataType::I32) return;
                Progression variable{merge->res};
                for (Block* latch : loop.latches)
                {
                    Operand* label = getLabelOperand(latch->blockId);
                    Operand* next  = merge->incomingVals.at(label);
                    if (next->getType() != OperandType::REG) return;
                    const Definition& source = values.lookup(next);
                    Update            update;
                    // 合流点若在循环体内，逐条检查各分支。循环头的其他合流值则属于
                    // 上一轮的状态，不能错认成本轮 if/else 刚刚选出的更新结果。
                    if (source.instruction && source.instruction->opcode == Operator::PHI &&
                        source.block != loop.header && dominance.dominates(loop.header->blockId, source.block->blockId))
                    {
                        update.join        = source.block;
                        PhiInst* selection = static_cast<PhiInst*>(source.instruction);
                        for (const std::pair<Operand* const, Operand*>& input : selection->incomingVals)
                            if (!collectPath(update, input.first, input.second, merge->res)) return;
                    }
                    else if (!collectPath(update, label, next, merge->res))
                        return;
                    variable.updates.push_back(std::move(update));
                }
                variable.merge = merge;
                append(std::move(variable));
            }

            // 第二步：从已知数列往下找仿射表达式（affine expression），即 a * i + b。
            // 可变的一侧必须是已登记的数列，另一侧在循环外就有值。乘法两侧都在变
            // （例如 i * i）时不能把乘积当作等差数列。
            void inspectArithmetic(ArithmeticInst* calculation)
            {
                if (values.lookup(calculation->res).useCount == 0) return;
                Operand* varying = calculation->lhs;
                Operand* fixed   = calculation->rhs;
                if (!progressions.count(varying)) std::swap(varying, fixed);
                if (!progressions.count(varying) || !availableBeforeLoop(fixed)) return;

                Progression& previous = progressions.at(varying);
                Progression  derived{calculation->res, &previous, calculation};
                derived.selected = calculation->opcode == Operator::MUL;
                // i * 0 始终为 0，i * 1 直接读 i。另建合流指令只会让 0 自我引用，
                // 或让第二份 i 与原变量并排递增。先记下替换，所有循环分析完再统一改读者。
                if (derived.selected && fixed == getImmeI32Operand(0))
                {
                    if (values.lookup(varying).useCount == 1) previous.selected = false;
                    values.replaceProduct(calculation->res, fixed);
                    return;
                }
                if (derived.selected && fixed == getImmeI32Operand(1))
                {
                    values.replaceProduct(calculation->res, varying);
                    derived.selected = false;
                    append(std::move(derived));
                    return;
                }
                // 7 * i 只被 +1 使用时，直接维护 7 * i + 1 一个结果就够了。
                // 若另有读者仍需 7 * i，则保留它的递推式，让读者们共享。
                if (previous.selected && values.lookup(varying).useCount == 1)
                {
                    previous.selected = false;
                    derived.selected  = true;
                }
                append(std::move(derived));
            }

            // 入口边上原样计算表达式，只把 i 换成这条边对应的初值。
            Operand* initialValue(const Progression& term, Block* entry)
            {
                if (!term.previous) return term.merge->incomingVals.at(getLabelOperand(entry->blockId));
                ArithmeticInst* calculation = term.calculation;
                Operand*        previous    = term.previous->edgeValue;
                Operand*        left        = calculation->lhs == term.previous->result ? previous : calculation->lhs;
                Operand*        right       = calculation->rhs == term.previous->result ? previous : calculation->rhs;
                return values.calculate(entry, calculation->opcode, left, right);
            }

            // 回边上需要的是差分。把上一项的差分记为 d，把固定操作数记为 c：
            //   x + c、c + x、x - c  的差分都是 d；c - x 为 -d；x * c 为 d * c。
            // 每种更新路径各有一个 d。各候选差分只依赖循环外的值，因此连 d * c 也放到循环前。
            Operand* difference(const Progression& term, size_t pathIndex)
            {
                if (!term.previous)
                {
                    Operand* total = getImmeI32Operand(0);
                    for (const Adjustment& adjustment : term.currentUpdate->paths[pathIndex].adjustments)
                        total = values.calculate(
                            beforeLoop, adjustment.subtract ? Operator::SUB : Operator::ADD, total, adjustment.amount);
                    return total;
                }
                Operand*        change        = term.previous->differences[pathIndex];
                ArithmeticInst* calculation   = term.calculation;
                const bool      variesOnRight = calculation->rhs == term.previous->result;
                if (calculation->opcode == Operator::MUL)
                    return values.calculate(
                        beforeLoop, Operator::MUL, change, variesOnRight ? calculation->lhs : calculation->rhs);
                if (calculation->opcode == Operator::SUB && variesOnRight)
                    return values.calculate(beforeLoop, Operator::SUB, getImmeI32Operand(0), change);
                return change;
            }

            // 若 if/else 分别让 i 增加 2 和 1，则 7 * i 相应地增加 14 和 7。
            // 在原来的合流点，用同样的前驱标签选差分，便能沿用程序本身的分支判断。
            // 只有一条路径，或者各条路径的差分都相同，就直接用这个值。
            Operand* selectDifference(const Progression& term)
            {
                Operand* first = term.differences.front();
                if (std::all_of(term.differences.begin(), term.differences.end(), [first](Operand* change) -> bool {
                        return change == first;
                    }))
                    return first;
                const Update& update    = *term.currentUpdate;
                PhiInst*      selection = new PhiInst(DataType::I32, values.newRegister());
                for (size_t position = 0; position < update.paths.size(); ++position)
                    selection->addIncoming(term.differences[position], update.paths[position].label);
                update.join->insertFront(selection);
                values.record(update.join, selection);
                return selection->res;
            }

            void buildRecurrences()
            {
                // 第三步：倒着标记依赖。若最终只维护 7 * i + 1，仍要用到 7 * i 和 i
                // 的初值与差分，但只需为最终结果创建一条合流指令。
                for (std::vector<Progression*>::reverse_iterator position = ordered.rbegin();
                    position != ordered.rend();
                    ++position)
                {
                    Progression& term = **position;
                    if (term.selected)
                    {
                        term.merge  = new PhiInst(DataType::I32, term.result);
                        term.needed = true;
                    }
                    if (term.needed && term.previous) term.previous->needed = true;
                }
                prepareInputs();
                // 首次到达循环头时要选初值。入口不止一个时，每条边可能带着不同的 i，
                // 所以按边分别求值，再让合流指令根据实际走过的路径选择。
                for (Block* entry : loop.entries)
                {
                    for (Progression* term : ordered)
                    {
                        if (!term->needed) continue;
                        term->edgeValue = initialValue(*term, entry);
                        if (term->selected) term->merge->addIncoming(term->edgeValue, getLabelOperand(entry->blockId));
                    }
                }
                // 其后每次回到循环头，才选“当前值 + 差分”。更新放在回边起点，而非
                // 原乘法所在的块：例如只有偶数轮访问数组，奇数轮也要跟着 i 更新位置。
                for (size_t latchIndex = 0; latchIndex < loop.latches.size(); ++latchIndex)
                {
                    Block* latch = loop.latches[latchIndex];
                    for (Progression* term : ordered)
                    {
                        if (!term->needed) continue;
                        term->currentUpdate =
                            term->previous ? term->previous->currentUpdate : &term->updates[latchIndex];
                        term->differences.clear();
                        for (size_t pathIndex = 0; pathIndex < term->currentUpdate->paths.size(); ++pathIndex)
                            term->differences.push_back(difference(*term, pathIndex));
                        if (!term->selected) continue;
                        Operand* next = values.calculate(latch, Operator::ADD, term->result, selectDifference(*term));
                        term->merge->addIncoming(next, getLabelOperand(latch->blockId));
                    }
                }

                // 新合流指令沿用原结果的寄存器名，使用处（例如数组下标）原封不动。
                // 循环头支配整个循环，原定义处一定能读到新结果。先删旧定义再插入新定义；
                // 中间链上失去最后一个读者的指令由后续无用定义删除统一处理。
                for (Block* block : loop.members)
                {
                    eraseInstructionsIf(*block, [this](Instruction* instruction) -> bool {
                        Operand* result = resultOf(instruction);
                        if (!result || !progressions.count(result) || !progressions.at(result).selected) return false;
                        values.removeUses(instruction);
                        return true;
                    });
                }
                for (Progression* term : ordered)
                {
                    if (!term->selected) continue;
                    loop.header->insertFront(term->merge);
                    values.record(loop.header, term->merge);
                }
            }

          public:
            LoopReduction(const Analysis::NaturalLoop& loop, const Analysis::DominanceInformation& dominance,
                FunctionValues& values, Block* beforeLoop)
                : loop(loop), dominance(dominance), values(values), beforeLoop(beforeLoop)
            {}

            void run()
            {
                // 逆后序（reverse postorder）保证普通计算的定义在使用之前。先收集可用的
                // 固定系数和步长；合流处的回边输入可能在后面才出现，需单独查定义表。
                collectCalculations();
                for (Instruction* instruction : loop.header->insts)
                {
                    if (instruction->opcode != Operator::PHI) break;
                    inspectMerge(static_cast<PhiInst*>(instruction));
                }
                if (ordered.empty()) return;

                for (ArithmeticInst* calculation : calculations) inspectArithmetic(calculation);
                if (std::any_of(
                        ordered.begin(), ordered.end(), [](const Progression* term) -> bool { return term->selected; }))
                    buildRecurrences();
            }
        };
    }  // namespace

    void InductionVariableStrengthReductionPass::runOnFunction(Function& function)
    {
        const std::vector<Analysis::NaturalLoop> loops = Analysis::findNaturalLoops(function);
        if (loops.empty()) return;
        const Analysis::DominanceInformation& dominance =
            *Analysis::analysisManager.get<Analysis::DominanceInformation>(function);
        FunctionValues values(function);
        for (const Analysis::NaturalLoop& loop : loops)
        {
            // 循环头的直接支配者（immediate dominator）是进循环前最后一个必经块。
            // 各条入口的初值可以不同，分别在入口前驱求；各条回边的差分在必经块求。
            const int parent = dominance.getImmediateDominators()[loop.header->blockId];
            if (parent < 0 || loop.entries.empty()) continue;
            LoopReduction(loop, dominance, values, function.getBlock(parent)).run();
        }
        values.applyReplacements();
    }
}  // namespace ME
