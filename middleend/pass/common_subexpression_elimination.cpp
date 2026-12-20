#include <middleend/pass/common_subexpression_elimination.h>
#include <middleend/pass/analysis/dominance_information.h>
#include <middleend/pass/instruction_operands.h>
#include <functional>
#include <unordered_map>
#include <utility>
#include <vector>

namespace ME
{
    namespace
    {
        // 判断两个算式能否共用结果，需要依次回答两个问题：
        //   ① 两条指令算的是同一个值吗？下面的 Expression 描述“算什么”。
        //   ② 走到第二条指令时，第一条一定已经执行了吗？稍后用支配树回答。
        // 例如 first = price * count 和 second = price * count 只有结果名字不同。
        // 所以查表的键（key）里要有运算和输入，却要把输出寄存器排除在外。
        struct Expression
        {
            Operator       operation;
            DataType       inputType;
            Operand*       firstInput;
            Operand*       secondInput        = nullptr;
            int            qualifier          = 0;  // 由运算种类决定含义：比较条件、转换目标类型或数组下标类型。
            const GEPInst* addressCalculation = nullptr;

            bool operator==(const Expression& other) const
            {
                // OperandFactory 为相同的操作数返回同一个对象。本表仅属于一个函数，
                // 其中每个寄存器只定义一次，因此比较指针就能判断是不是同一个输入。
                if (operation != other.operation || inputType != other.inputType || qualifier != other.qualifier ||
                    firstInput != other.firstInput || secondInput != other.secondInput)
                    return false;

                // 只有地址计算需要更多输入。例如二维数组每行有 4 个或 8 个元素，
                // 同样的基址加上下标 [1][0] 分别要跳过 4 个或 8 个元素。表里借用保留
                // 指令的维度和下标列表，避免为每次查表复制两个长度可变的数组。
                return !addressCalculation || (addressCalculation->dims == other.addressCalculation->dims &&
                                                  addressCalculation->idxs == other.addressCalculation->idxs);
            }
        };

        // 哈希表（hash table）先按散列值缩小查找范围，再用上面的 == 精确比较。
        // 散列值相同的两个不同算式只会多做一次比较，仍能分清。
        struct ExpressionHash
        {
            template <typename Field>
            static void combine(size_t& hash, Field field)
            {
                // 乘法让靠前的字段获得不同权重，使减法等运算的输入顺序影响结果。
                hash = hash * 1000003 + std::hash<Field>{}(field);
            }

            size_t operator()(const Expression& expression) const
            {
                size_t hash = static_cast<size_t>(expression.operation);
                combine(hash, expression.inputType);
                combine(hash, expression.qualifier);
                combine(hash, expression.firstInput);
                combine(hash, expression.secondInput);
                if (expression.addressCalculation)
                {
                    for (int dimension : expression.addressCalculation->dims) combine(hash, dimension);
                    for (Operand* index : expression.addressCalculation->idxs) combine(hash, index);
                }
                return hash;
            }
        };

        Expression binaryExpression(Operator operation, DataType inputType, Operand* left, Operand* right,
            bool interchangeable, int comparisonCondition = 0)
        {
            // 交换律允许把 price * count 和 count * price 写成同一种查表形式。
            // std::less 提供统一的指针顺序，只改变键中副本的次序，原指令保持原样。
            // 减法和除法必须区分左右输入，所以只有满足交换律的运算才走这一步。
            if (interchangeable && std::less<Operand*>{}(right, left)) std::swap(left, right);
            return {operation, inputType, left, right, comparisonCondition};
        }

        // 只为 isScalarOperation 认可的指令建键。算地址只依赖基址与下标，
        // 而读取地址中的值还取决于期间有没有写入，因此 load 和 call 留给访存分析。
        Expression describeExpression(const Instruction& instruction)
        {
            const Operator operation = instruction.opcode;
            switch (operation)
            {
                case Operator::ICMP:
                {
                    const IcmpInst& comparison = static_cast<const IcmpInst&>(instruction);
                    const bool      symmetric  = comparison.cond == ICmpOp::EQ || comparison.cond == ICmpOp::NE;
                    return binaryExpression(operation,
                        comparison.dt,
                        comparison.lhs,
                        comparison.rhs,
                        symmetric,
                        static_cast<int>(comparison.cond));
                }
                case Operator::FCMP:
                {
                    // 浮点比较还要区分有序和无序：当输入中含有“非数”（NaN）时，
                    // 有序比较为假，无序比较为真。完整保留比较条件才能区分这两类结果。
                    const FcmpInst& comparison = static_cast<const FcmpInst&>(instruction);
                    const FCmpOp    condition  = comparison.cond;
                    const bool      symmetric  = condition == FCmpOp::OEQ || condition == FCmpOp::ONE ||
                                                 condition == FCmpOp::UEQ || condition == FCmpOp::UNE ||
                                                 condition == FCmpOp::ORD || condition == FCmpOp::UNO;
                    return binaryExpression(operation,
                        comparison.dt,
                        comparison.lhs,
                        comparison.rhs,
                        symmetric,
                        static_cast<int>(condition));
                }
                case Operator::GETELEMENTPTR:
                {
                    const GEPInst& address = static_cast<const GEPInst&>(instruction);
                    return {
                        operation, address.dt, address.basePtr, nullptr, static_cast<int>(address.idxType), &address};
                }
                case Operator::ZEXT:
                {
                    const ZextInst& extension = static_cast<const ZextInst&>(instruction);
                    return {operation, extension.from, extension.src, nullptr, static_cast<int>(extension.to)};
                }
                case Operator::FPTOSI:
                    return {operation, DataType::F32, static_cast<const FP2SIInst&>(instruction).src};
                case Operator::SITOFP:
                    return {operation, DataType::I32, static_cast<const SI2FPInst&>(instruction).src};
                default:
                {
                    const ArithmeticInst& arithmetic = static_cast<const ArithmeticInst&>(instruction);
                    const bool commutative           = operation == Operator::ADD || operation == Operator::MUL ||
                                                       operation == Operator::BITXOR || operation == Operator::BITAND ||
                                                       operation == Operator::FADD || operation == Operator::FMUL;
                    return binaryExpression(operation, arithmetic.dt, arithmetic.lhs, arithmetic.rhs, commutative);
                }
            }
        }

        struct PreviousCalculation
        {
            size_t   blockNumber;
            Operand* result;
        };

        using ExpressionTable = std::unordered_map<Expression, PreviousCalculation, ExpressionHash>;

        // 表中为每种算式保留一个可复用的计算结果。返回空指针表示要保留当前指令。
        Operand* findReusableResult(ExpressionTable& previousCalculations,
            const Analysis::DominanceInformation& dominance, const Expression& expression, PreviousCalculation current)
        {
            // 首次出现就直接登记。try_emplace 的第二个返回值表示是否刚插入了新记录。
            const std::pair<ExpressionTable::iterator, bool> insertion =
                previousCalculations.try_emplace(expression, current);
            if (insertion.second) return nullptr;

            PreviousCalculation& previous = insertion.first->second;
            if (dominance.dominates(previous.blockNumber, current.blockNumber)) return previous.result;

            // 例如 if 的两臂分别计算相同的乘积，走 else 时可能从未进入 then。
            // 深度优先遍历一旦离开 then 的支配子树就不会再回来，旧结果对后续块
            // 都不可用；用本次结果接替它，供当前子树查询。
            previous = current;
            return nullptr;
        }
    }  // namespace

    void CommonSubexpressionEliminationPass::runOnFunction(Function& function)
    {
        if (function.blocks.empty()) return;
        const Analysis::DominanceInformation& dominance =
            *Analysis::analysisManager.get<Analysis::DominanceInformation>(function);
        ExpressionTable previousCalculations;
        Replacements    replacements;

        // 支配（dominance）指：从入口到达后一个块的每条路径都经过前一个块。
        // 从入口 0 开始，先看父块，再逐棵处理子树，块内则按原有指令顺序扫描。
        // 这样查表命中时，提供结果的指令在同一块内一定更早；跨块时还要验证支配关系。
        std::vector<size_t> pendingBlocks{0};
        while (!pendingBlocks.empty())
        {
            const size_t blockNumber = pendingBlocks.back();
            pendingBlocks.pop_back();
            const std::vector<int>& children = dominance.getDominatorTree()[blockNumber];
            pendingBlocks.insert(pendingBlocks.end(), children.begin(), children.end());

            eraseInstructionsIf(*function.getBlock(blockNumber), [&](Instruction* instruction) -> bool {
                if (!isScalarOperation(instruction)) return false;

                // 先替换输入，再查表。若 second 已换成 first，那么 second + 1
                // 和 first + 1 在本轮就能继续合并，整条重复计算链都能消掉。
                forEachUse(instruction, [&](Operand*& input) -> void { input = replacements.resolve(input); });
                const Expression          expression = describeExpression(*instruction);
                const PreviousCalculation current{blockNumber, resultOf(instruction)};
                Operand* existing = findReusableResult(previousCalculations, dominance, expression, current);
                if (!existing) return false;

                // 只删除重复指令。它的结果寄存器由操作数工厂持有，仍可作为替换表的键。
                replacements.add(current.result, existing);
                return true;
            });
        }

        // 返回、写内存和调用也可能读取已删结果。循环头的 φ（phi）指令甚至先于
        // 提供回边值的指令被访问，所以等替换表完整后，再统一改写所有使用位置。
        replacements.apply(function);
    }
}  // namespace ME
