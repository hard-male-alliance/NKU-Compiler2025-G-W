#include <middleend/pass/common_subexpression_elimination.h>
#include <middleend/pass/analysis/dominance_information.h>
#include <middleend/pass/instruction_operands.h>
#include <functional>
#include <unordered_map>
#include <utility>
#include <vector>

namespace ME
{
    // 从文件末尾 runOnFunction 看遍历顺序，再回到 describeExpression 和
    // findReusableResult 看怎样查表。拿 examples/optimization.sy 的 sharedProduct 试算：
    //   内存提升后（用 L、R 表示形参 left、right）       复用后
    //   Block1: p = L * R; if (L < R) 去 2，否则去 3     保留 p = L * R
    //   Block2: q = R * L; return p + q                  改成 return p + p
    //   Block3: r = L * R; return p - r                  改成 return p - p
    // 原始 IR 用不同的 load 读取同一形参。内存提升把那些临时名字换成 L、R，
    // 这时比较输入就能认出重复乘法。最后一行保留了减法，化简 p - p 是另一项优化。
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
                // 按字段试一遍：L+R 和 L*R 的 operation 不同；L<R 和 L>R 都是 ICMP，
                // 输入也一样，靠 qualifier 里保存的比较条件（predicate）分开。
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
        // 同一个键必须算出同一个散列值：例如两个 GEP 指令对象的地址各不相同，
        // 这里和 == 一样取出维度和下标内容来算。反过来，若两个不同的键恰好
        // 得到同一散列值，查找时还会用 == 把它们分开。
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
            // 这个次序和 L、R 的运行时大小无关，目的是让 (L,R) 与 (R,L) 排完完全相同。
            // 减法和除法必须区分左右输入，所以只有满足交换律的运算才走这一步。
            if (interchangeable && std::less<Operand*>{}(right, left)) std::swap(left, right);
            // 下方的 return {...} 按 Expression 中的字段顺序填表。这里第五项填入
            // qualifier，没写出的第六项 addressCalculation 采用默认值 nullptr。
            return {operation, inputType, left, right, comparisonCondition};
        }

        // 只为 isScalarOperation 认可的指令建键。例如读 a[i]、写 a[i] = 9、再读 a[i]：
        // 同一数组、同一下标，两次算地址（getelementptr，GEP）的结果可以共用，
        // 两次读到的数字却可能不同。因此这里给 GEP 建键，load 和 call 留给访存分析。
        Expression describeExpression(const Instruction& instruction)
        {
            // 先按 opcode 识别指令种类，再用 static_cast 把通用的 Instruction 看成对应
            // 子类，才能读取该种指令特有的字段。最后的 default 对应筛选后剩下的算术指令。
            const Operator operation = instruction.opcode;
            switch (operation)
            {
                case Operator::ICMP:
                {
                    // a == b、a != b 都可以左右交换；a < b 直接交换就变成了 b < a。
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
                    // 零扩展（zero extension）在高位补 0。除了原来的输入类型 from，
                    // 还要记录扩展到了多少位 to。下面两种浮点与整数的转换则各有固定类型。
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

        // 表里每个键只对应一个候选。例如 sharedProduct 查询整数乘法这一行：
        //   (MUL, I32, 排好序的 L 和 R) → {blockNumber: 1, result: p}
        // 返回 p 表示“删掉当前指令，以后直接用 p”；返回空指针表示“保留当前指令”。
        Operand* findReusableResult(ExpressionTable& previousCalculations,
            const Analysis::DominanceInformation& dominance, const Expression& expression, PreviousCalculation current)
        {
            // try_emplace 遇到新键就登记 current，遇到旧键就保留旧记录。
            // insertion.second 回答“这一行刚刚插入吗？”；insertion.first 指向这一行，
            // 所以 insertion.first->second 取出的是这一行的值 PreviousCalculation。
            const std::pair<ExpressionTable::iterator, bool> insertion =
                previousCalculations.try_emplace(expression, current);
            if (insertion.second) return nullptr;

            PreviousCalculation& previous = insertion.first->second;
            if (dominance.dominates(previous.blockNumber, current.blockNumber)) return previous.result;

            // 为什么一行只记一个候选？对照 tests/lab4_test.py 的 “sibling products”：
            // 乘法只出现在 if 的两臂。假设先处理 else，再处理 then，查到的乘积来自 else，
            // 而走 then 的路径绕开了 else，故两条乘法都保留。此时表项改指向 then。
            //
            // 这个覆盖依赖下方的深度优先顺序：当旧块未支配当前块时，旧块的整棵支配子树
            // 已经访问完，之后也用不上它。反过来，若分支前有 p（开头的例子），上面的
            // return 会先返回 p，表里一直留着 p，所以处理完一臂，另一臂照样可以用 p。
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

        // 两张表的方向不同：previousCalculations 由“算式”找“之前的结果”，
        // replacements 由“要删的结果名”找“改用的名字”。开头的例子会登记 q → p、r → p。
        // 支配（dominance）指：从入口到达后一个块的每条路径都经过前一个块。
        // 从入口 0 开始，先看父块，再逐棵处理子树，块内则按原有指令顺序扫描。
        // 这样查表命中时，提供结果的指令在同一块内一定更早；跨块时还要验证支配关系。
        std::vector<size_t> pendingBlocks{0};
        while (!pendingBlocks.empty())
        {
            const size_t blockNumber = pendingBlocks.back();
            pendingBlocks.pop_back();
            // pendingBlocks 当栈用，后放进来的先处理。若孩子依次压入 2、3，接着会处理
            // 3 和它的所有后代，最后才轮到 2。这个次序用于分析；运行程序时只走选中的分支。
            const std::vector<int>& children = dominance.getDominatorTree()[blockNumber];
            pendingBlocks.insert(pendingBlocks.end(), children.begin(), children.end());

            eraseInstructionsIf(*function.getBlock(blockNumber), [&](Instruction* instruction) -> bool {
                if (!isScalarOperation(instruction)) return false;

                // 先替换输入，再查表。若 q 已换成 p，那么 q + 1 和 p + 1 在本轮
                // 就能继续合并。Operand*& 让赋值直接改写当前指令的输入位置。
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
