#ifndef SYSY_INSTRUCTION_OPERANDS_H
#define SYSY_INSTRUCTION_OPERANDS_H

#include <middleend/module/ir_function.h>

namespace ME
{
    // 把一条指令当成一句话来读：result = left + right。
    // 左边是它定义的结果（definition），右边是它使用的输入（use）。
    // 还有第三类名字：跳转标签。它回答“下一步去哪儿”，而非“拿哪个数来算”。
    //
    // 查阅框架提供的指令字段时可对照 middleend/module/ir_instruction.h：
    //   lhs / rhs = left-hand side / right-hand side，二元运算左右两个输入；
    //   ptr / val = pointer / value，读写的地址和写入的内容；
    //   dt / res  = data type / result，数据类型和结果寄存器；
    //   GEPInst   = getelementptr instruction，用基址和下标计算元素地址的指令。
    bool          isArithmetic(Operator operation);
    bool          isScalarOperation(const Instruction* instruction);
    Operand*      resultOf(const Instruction* instruction);
    inline size_t labelNumber(const Operand* label) { return static_cast<const LabelOperand*>(label)->lnum; }

    // 归纳变量的初值、步长和数组的固定偏移都按同一套 32 位加、减、乘规则计算。
    int calculateInteger(Operator operation, int left, int right);

    // 对条件跳转，两个出口都属于控制流图，即使条件只有一个。
    // 访问函数若接收 Operand*&，还可以原地修改跳转的目的地，例如插入循环前置块时。
    template <typename Visit>
    void forEachTarget(Instruction* instruction, Visit visit)
    {
        if (instruction->opcode == Operator::BR_UNCOND) visit(static_cast<BrUncondInst*>(instruction)->target);
        if (instruction->opcode != Operator::BR_COND) return;
        BrCondInst* branch = static_cast<BrCondInst*>(instruction);
        visit(branch->trueTar);
        visit(branch->falseTar);
    }

    // 这里统一列出各种指令读取的数据。计数和改名都走同一张清单：
    // 计数时用 Operand* 观察值；改名时用 Operand*& 操作存放这个值的位置。
    // 同一个值出现在两个位置，要访问两次，例：square = number * number。
    template <typename Visit>
    void forEachUse(Instruction* instruction, Visit visit)
    {
        switch (instruction->opcode)
        {
            case Operator::LOAD: visit(static_cast<LoadInst*>(instruction)->ptr); break;
            case Operator::STORE:
            {
                // store 把一个值写到一个地址：数值和地址都是输入。
                StoreInst* store = static_cast<StoreInst*>(instruction);
                visit(store->val);
                visit(store->ptr);
                break;
            }
            case Operator::ICMP:
            {
                IcmpInst* comparison = static_cast<IcmpInst*>(instruction);
                visit(comparison->lhs);
                visit(comparison->rhs);
                break;
            }
            case Operator::FCMP:
            {
                FcmpInst* comparison = static_cast<FcmpInst*>(instruction);
                visit(comparison->lhs);
                visit(comparison->rhs);
                break;
            }
            case Operator::ALLOCA:
            {
                // 动态分配还要读“分配多少个元素”。漏掉它会误删计算长度的指令。
                Operand*& length = static_cast<AllocaInst*>(instruction)->elementCount;
                if (length) visit(length);
                break;
            }
            case Operator::BR_COND: visit(static_cast<BrCondInst*>(instruction)->cond); break;
            case Operator::CALL:
                for (std::pair<DataType, Operand*>& argument : static_cast<CallInst*>(instruction)->args)
                    visit(argument.second);
                break;
            case Operator::RET:
            {
                Operand*& returnValue = static_cast<RetInst*>(instruction)->res;
                if (returnValue) visit(returnValue);
                break;
            }
            case Operator::GETELEMENTPTR:
            {
                GEPInst* address = static_cast<GEPInst*>(instruction);
                visit(address->basePtr);
                for (Operand*& index : address->idxs) visit(index);
                break;
            }
            case Operator::FPTOSI: visit(static_cast<FP2SIInst*>(instruction)->src); break;
            case Operator::SITOFP: visit(static_cast<SI2FPInst*>(instruction)->src); break;
            case Operator::ZEXT: visit(static_cast<ZextInst*>(instruction)->src); break;
            case Operator::PHI:
                // φ（phi）像一张选择表：从哪个前驱块来，就选哪一行的值。
                // 每行的键是前驱标签，只有第二项才是能被其他数值替换的输入。
                for (std::pair<Operand* const, Operand*>& incoming : static_cast<PhiInst*>(instruction)->incomingVals)
                    visit(incoming.second);
                break;
            default:
                if (isArithmetic(instruction->opcode))
                {
                    ArithmeticInst* calculation = static_cast<ArithmeticInst*>(instruction);
                    visit(calculation->lhs);
                    visit(calculation->rhs);
                }
                break;
        }
    }

    // 按原顺序各看一次。output 指向下一个空位，留下的指令依次填进去。
    // 例如 [保留甲, 删除乙, 保留丙] 先把丙填到乙的位置，再一次截去尾巴。
    // This keeps long blocks linear and gives instruction deletion a single owner.
    template <typename Predicate>
    void eraseInstructionsIf(Block& block, Predicate shouldErase)
    {
        std::deque<Instruction*>::iterator output = block.insts.begin();
        for (Instruction* instruction : block.insts)
        {
            if (shouldErase(instruction))
                delete instruction;
            else
                *output++ = instruction;
        }
        block.insts.erase(output, block.insts.end());
    }

    // 替换表只属于当前函数，另一个函数的同号寄存器代表另一个值。
    // 先登记“旧结果改用哪个值”，再统一回填，连先出现、后得到答案的循环回边也能处理。
    class Replacements
    {
        std::vector<Operand*> substitutes;

      public:
        void     add(Operand* original, Operand* substitute);
        Operand* resolve(Operand* value);
        void     apply(Function& function);
    };
}  // namespace ME

#endif
