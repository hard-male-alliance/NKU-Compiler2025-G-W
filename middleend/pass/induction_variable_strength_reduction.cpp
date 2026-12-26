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
        // 对照 examples/optimization.sy 的 progression(9)，把 index 简写作 i。
        // 每次回到循环头，i 加 2。能否也靠一次加法得到新一轮的 position？
        //
        //     到达循环头     第 1 次   第 2 次   第 3 次   第 4 次
        //     i                3         5         7         9
        //     7 * i + 1       22        36        50        64
        //     累加前的 sum     0        22        58       108
        //
        // “下一轮的值 - 这一轮的值”叫差分（finite difference）。
        // 计算 (7 * (i + 2) + 1) - (7 * i + 1)，含 i 的项和偏移量 1 都抵消，只剩 14。
        // 因此只需在进入循环时算一次 22，之后每次绕回来加 14 即可。
        // 第四次判断 9 < 9 为假，虽然递推已算出 64，程序直接返回 108。若上界是 3，
        // 第一次判断就会返回 0。原来的 i 仍然负责判断，循环体执行次数保持原样。
        //
        // 对着 -llvm -O1 的输出读（块号见 analysis/natural_loop.h）。把寄存器改写成好读的名字：
        //   Block2 循环头：  position = phi [22, Block1], [nextPosition, Block4]
        //   Block3 循环体：  nextSum = sum + position
        //   Block4 回边起点：nextPosition = position + 14，然后跳回 Block2
        // 方括号表示 [值, 刚走过的前驱块]。φ 按来路选一项，第一次只取 22；
        // 从 Block4 回来时才取 nextPosition，正好能用刚算出的值。
        //
        // 上表是程序运行时的情形。下面的 C++ 在编译时只看指令：即便上界来自输入，
        // 也能从 φ 和加法认出 i 的步长，再为 position 生成一条适用于任意轮数的递推式。

        struct Definition
        {
            Block*       block       = nullptr;
            Instruction* instruction = nullptr;
            size_t       useCount    = 0;
        };

        // 静态单赋值（static single assignment，SSA）中，每个寄存器名只有一处定义。
        // “静态”指写在中间代码里的位置。同一条 φ 每次执行，选出的值可以不同。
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
                // 例：t = 7 * i。给 t 填定义位置，给 i 增加一次使用。useCount 数的是输入
                // 出现几次，和循环跑几轮无关。先扫到 φ 时也能先给后面才定义的输入计数，
                // 因为一开始就按函数的最大寄存器号开好了表，填定义时会保留已有计数。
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

            // calculate 返回一个“表示计算结果的操作数”。两个常量在编译时就能算：
            // 7 * 3 得到立即数 21。若列数来自输入，7 * 列数可能需要一条新指令，
            // 返回的就是将来装结果的寄存器名。调用者可继续把两种结果送入下一次计算。
            // 只生成普通的 32 位整数加、减、乘。即使循环执行零次，提前算出初值和差分
            // 也没有可见副作用。这些等式取低 32 位后仍成立；浮点数逐次舍入，结论会变。
            Operand* calculate(Block* block, Operator operation, Operand* left, Operand* right)
            {
                if (left->getType() == OperandType::IMMEI32 && right->getType() == OperandType::IMMEI32)
                {
                    // 和 IR 的普通 i32 运算使用同一套回绕规则，见 instruction_operands.cpp。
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

        // 从小到大读三层记录：一次加减（Adjustment）→ 一条更新路径（UpdatePath）
        // → 一条回边上所有可能的更新（Update）。步长就是沿这条路径 i 一共改变了多少。
        // 例如 i = i - 2 + stride 含两项：减 2、加 stride，步长是 -2 + stride。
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

        // 同样是走 A 加 2、走 B 加 1，看清最后的箭头，才能为新变量选对步长：
        //   A → H，B → H：两条回边（back edge），各有一个 Update，各有一条路径。
        //                  例如 while 里 A 以 continue 结束，B 走到循环体末尾。
        //   A → J，B → J，J → H：一条回边，一个 Update。若 J 用 φ 选出更新值，
        //                  join 就是 J，paths 保留两条路径，label 分别指向 A、B。
        // H 表示循环头。tests/lab4_test.py 的 "two backedges" 和 "merged steps"
        // 分别演示这两种图形，具体系数和步长见各自的源程序。
        struct Update
        {
            Block*                  join = nullptr;
            std::vector<UpdatePath> paths;
        };

        // 每个对象记录一条递推关系（recurrence）。链首来自循环头的合流指令（Phi），
        // 后面的表达式由前一项算出：例如 i → 7 * i → 7 * i + 1。多条链可以共享前缀。
        // 若每轮只有一种更新，变量就像等差数列一样变化；多种更新时，各路径分别计算差分。
        //
        // previous 沿着“这条算式用了谁”往回指，指向同一轮的上一项。比如 position 用了
        // t = 7 * i，所以 position.previous 指向 t。真正联系前后两轮的是循环头的 φ。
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

            // 这里的“固定”指本次进入循环后各轮都一样，值可以在运行时才知道。
            // 例如外层 row、内层 column，计算 2 * column + row 时，row 对内层就是固定值。
            // 立即数直接可用；参数也直接可用（参数的定义在函数签名里，所以 block 为空）。
            // 其他值要么在可提前算的表中，要么定义块严格支配循环头，即进循环前必经它。
            // 还要排除头本身：头支配自己，但它的 φ 每轮都可能传来一个新值。
            bool availableBeforeLoop(Operand* value) const
            {
                if (value->getType() != OperandType::REG || movableInputs.count(value)) return true;
                const Block* block = values.lookup(value).block;
                return !block || (block != loop.header && dominance.dominates(block->blockId, loop.header->blockId));
            }

            // 设 scale 是参数，t = scale + 1，p = index * t。两条都放进 calculations
            // 等待识别递推式；只有 t 的两个输入都固定，所以 movableInputs 里只记 t。
            // 先记为 Candidate（能提前算），到 prepareInputs 才判定 Required（确实要搬）。
            // 限制在 32 位加减乘，因此不会把除零、越界访问或函数调用提前到跳过循环体的路径上。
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
                // 按原来的依赖顺序搬指令，原来的步长更新也能共享结果。remove_if 把留下的
                // 指针排到容器前端，erase 缩短容器。搬走的指令已归 beforeLoop 所有，
                // 这里要移除的是旧位置上的指针，若调用 eraseInstructionsIf 就会销毁指令本身。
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
                    // 2 + i 与 i + 2 的拆法相同：把要继续追踪的 i 留在 value，固定项放在 amount。
                    // 对 i - 2 则保留减号。倒着拆 i - 2 + stride 会先记 +stride、再记 -2；
                    // 两项都独立于 i，稍后从 0 开始加减，仍能得到本路径的总步长。
                    if (instruction->opcode == Operator::ADD && availableBeforeLoop(value)) std::swap(value, amount);
                    if (!availableBeforeLoop(amount)) return false;
                    path.adjustments.push_back({amount, instruction->opcode == Operator::SUB});
                }
                // i 原样回到循环头时，调整项为空，差分自然是 0。
                update.paths.push_back(std::move(path));
                return true;
            }

            // 一条 φ 的结果是不是基本归纳变量，关键看它从各条回边拿到了什么：
            //   i   = phi [3, Block1], [nextI, Block4]：nextI = i + 2，拆到 i，收下步长 +2。
            //   sum = phi [0, Block1], [nextSum, Block4]：nextSum = sum + position，
            //         position 每轮都在变。sum 虽然也在累加，这里只登记步长固定的 i。
            // 每条回边的每种路径都要能拆回同一个原值。全部成功才 append，避免只维护部分路径。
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
            // a、b 在循环中固定。每次对已知数列加、减、乘一个固定值，仍有这种形式，
            // 所以沿着指令就能识别整条链。i * i 两边都在变：i 加 1 时平方增加 2*i + 1，
            // 差分本身还含 i，这条链就到此为止。
            void inspectArithmetic(ArithmeticInst* calculation)
            {
                if (values.lookup(calculation->res).useCount == 0) return;
                Operand* varying = calculation->lhs;
                Operand* fixed   = calculation->rhs;
                // 这里交换的是两个局部变量，便于查表。原指令左右顺序仍保存在 calculation 中；
                // 对 10 - i，稍后算初值和差分都要知道 i 原本在右边。
                if (!progressions.count(varying)) std::swap(varying, fixed);
                if (!progressions.count(varying) || !availableBeforeLoop(fixed)) return;

                Progression& previous = progressions.at(varying);
                Progression  derived{calculation->res, &previous, calculation};
                derived.selected = calculation->opcode == Operator::MUL;
                // i * 0 始终为 0，i * 1 直接读 i。若另建 φ，前者从 0 开始每轮加 0，
                // 后者会让第二份 i 与原变量并排递增。先记下替换，所有循环分析完再统一改读者。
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
                // 处理 t = 7 * i 时先选中 t；再看到 position = t + 1，若 t 只用在这里，
                // 就把“每轮更新”移交给 position，只维护一个结果。若别处也用 t，保留 t
                // 的递推式，让读者们共享，原来的 +1 直接读它。纯加法链本身不会触发这次优化。
                if (previous.selected && values.lookup(varying).useCount == 1)
                {
                    previous.selected = false;
                    derived.selected  = true;
                }
                append(std::move(derived));
            }

            // 入口边上原样计算表达式。链首从 φ 按入口标签取出 i 的初值；每个派生项
            // 只把上一步的寄存器换成该步刚算好的初值。沿 i → t → position 依次得到
            // 3 → 7 * 3 = 21 → 21 + 1 = 22。若另一入口 i = 5，这条边就带来 36。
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
            // 例如 i 从 7 减到 5，d = -2；7 * i 从 49 减到 35，变化 -14；10 - i
            // 却从 3 增到 5，变化 +2。这就解释了下面为何要问变化的量是否在减号右边。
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

            // 回到 Update 旁的例子。若 A、B 各自跳回头，就在各自的块里分别加 14、加 7。
            // 若两条路径先在 J 汇合，共用一条回边，就在 J 排两张选择表（用伪代码写）：
            //   nextI = phi [i + 2, A], [i + 1, B]    原程序已有的选择
            //   delta = phi [14,    A], [7,     B]    新增：7 * i 的差分
            // 两条 φ 根据同一个前驱标签选值：从 A 来就选 i + 2 和 14，无需再算一次分支条件。
            // 只有一条路径，或所有差分都指向同一操作数，就直接用它，连第二张表也省下。
            // 操作数工厂复用同值立即数和同号寄存器，所以这里可以比较指针。两个不同寄存器
            // 在某次运行中恰好装着同一个数，仍然按各自的路径选择。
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
                // 对照 progression，按 ordered 的次序列出逆向标记后的状态和后续正向计算的结果：
                //
                //   原结果    算式                selected   needed    初值 edgeValue   差分 differences
                //   %reg_18   i                       否       是             3                 [2]
                //   %reg_10   t = 7 * i               否       是            21                [14]
                //   %reg_11   position = t + 1        是       是            22                [14]
                //   %reg_16   nextI = i + 2           否       否             —                  —
                //
                // 编号取自本趟优化开始时的指令（最终输出中 %reg_10 会被删掉）。i 已经有 φ。
                // nextI 的加法仍在给 i 提供更新，计算 position 的初值和差分只需从中提取步长 2。
                // 从后往前处理保证轮到 t 之前，position 已经通知它“我用得上你”。
                for (std::vector<Progression*>::reverse_iterator position = ordered.rbegin();
                    position != ordered.rend();
                    ++position)
                {
                    // ordered 存的是指针。*position 取出表中指针，再解引用一次就拿到对应的记录。
                    Progression& term = **position;
                    if (term.selected)
                    {
                        term.merge  = new PhiInst(DataType::I32, term.result);
                        term.needed = true;
                    }
                    if (term.needed && term.previous) term.previous->needed = true;
                }
                prepareInputs();
                // 按入口边各算一遍初值。先算完这条边上的整条链，把结果和前驱标签写入 φ，
                // 下一条入口边就能复用 edgeValue 字段。这里的循环次数是入口边数，与 limit 无关。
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
                        // latchIndex 选“从哪个块跳回来”，pathIndex 选“汇合前走了哪条路”。
                        // 整条链共用链首的路径列表，这样 t.differences[k] 和 i.differences[k]
                        // 必然指同一路。换回边时路径数可能改变，先清空上一条边的差分。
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

                // 先删 position = t + 1，再把同名的 position = phi ... 插到头部。
                // 循环头支配整个循环，所以原来使用 position 的 sum + position 仍能读到它。
                // 这一步过后还能看到 t = 7 * i！removeUses 已将 t 的使用次数减到 0，
                // optimize.cpp 末尾的 RemoveUnusedDefinitionsPass 才会重新计数并删掉乘法。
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
                // progression 中先得到 calculations = [7*i, t+1, sum+position, i+2]。
                collectCalculations();
                // 第一步：只检查循环头起始处连续的 φ。这里从 sum 和 i 两条 φ 中认出 i。
                for (Instruction* instruction : loop.header->insts)
                {
                    if (instruction->opcode != Operator::PHI) break;
                    inspectMerge(static_cast<PhiInst*>(instruction));
                }
                if (ordered.empty()) return;

                // 第二步：顺着上面的算式找派生项。第三步：只要有一项选中，才生成递推指令。
                // 乘 0、乘 1 的简化另记在函数的替换表中，即使这里跳过第三步，也会在函数末尾生效。
                for (ArithmeticInst* calculation : calculations) inspectArithmetic(calculation);
                if (std::any_of(
                        ordered.begin(), ordered.end(), [](const Progression* term) -> bool { return term->selected; }))
                    buildRecurrences();
            }
        };
    }  // namespace

    void InductionVariableStrengthReductionPass::runOnFunction(Function& function)
    {
        // 每个函数建一张定义表，每个自然循环单独识别数列。从内到外做：内层循环
        // 生成的初值计算可能恰好位于外层循环中，外层随后还能看到它。这里仅改指令，
        // 所有跳转保持原样，所以整趟处理都可以共用这份成员列表和支配关系。
        const std::vector<Analysis::NaturalLoop> loops = Analysis::findNaturalLoops(function);
        if (loops.empty()) return;
        const Analysis::DominanceInformation& dominance =
            *Analysis::analysisManager.get<Analysis::DominanceInformation>(function);
        FunctionValues values(function);
        for (const Analysis::NaturalLoop& loop : loops)
        {
            // 循环头的直接支配者（immediate dominator）是进循环前最后一个必经块。
            // 各条入口的初值可以不同，分别在入口前驱求；每种可能的差分在必经块
            // beforeLoop 预先算好，循环内只需选值和相加。若有多个入口前驱，beforeLoop
            // 可能在它们分岔之前。算法需要这个计算位置和至少一条提供初值的入口边。
            const int parent = dominance.getImmediateDominators()[loop.header->blockId];
            if (parent < 0 || loop.entries.empty()) continue;
            LoopReduction(loop, dominance, values, function.getBlock(parent)).run();
        }
        values.applyReplacements();
    }
}  // namespace ME
