#ifndef SYSY_INSTRUCTION_OPERANDS_H
#define SYSY_INSTRUCTION_OPERANDS_H

#include <middleend/module/ir_function.h>

namespace ME
{
    // 读中间表示（intermediate representation，IR）时，先把指令里出现的名字分成三类：
    //   resultOf     找它定义（define）的新结果，像一次算术运算等号左边的名字；
    //   forEachUse   找它使用（use）的每个输入，包括地址和直接写在指令里的常数；
    //   forEachTarget 找它可能跳到的目标（target）。标签只指路，数值替换时要保留它。
    //
    // 取 examples/lab4_basics.sy 中的几行，把 %reg_3 简写作 r3，%Block2 简写作 B2：
    //   指令（简写）                 定义       使用         跳转目标
    //   r1 = alloca i32             r1         —            —       r1 是地址
    //   store 4, r1                 —          4, r1        —       写入该地址
    //   r2 = load r1                r2         r1           —       r2 是读出的数
    //   r3 = add r2, 3              r3         r2, 3        —
    //   br r5, B2, B3               —          r5           B2, B3
    //   r11 = phi [1,B1], [2,B2]   r11        1, 2         —       B1、B2 说明来路
    //   ret r11                     —          r11          —
    // 前四行来自 straight 的 -O0，后三行来自 choose 的 -O1。换函数后，编号也重新解释。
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

    // Visit 是调用方传来的做法，常见写法是就地定义的小函数（lambda）：
    //   forEachTarget(inst, [&](Operand* label) { ... });
    // 对上表那条 br，先拿 B2 执行一次花括号里的代码，再拿 B3 执行一次。
    // 这叫回调（callback）。[&] 让小函数能直接使用和修改外层局部变量，例如建图时的边表。
    // 无条件跳转只有一个目标；ret 结束当前函数，在本函数里没有下一块。
    template <typename Visit>
    void forEachTarget(Instruction* instruction, Visit visit)
    {
        if (instruction->opcode == Operator::BR_UNCOND) visit(static_cast<BrUncondInst*>(instruction)->target);
        if (instruction->opcode != Operator::BR_COND) return;
        BrCondInst* branch = static_cast<BrCondInst*>(instruction);
        visit(branch->trueTar);
        visit(branch->falseTar);
    }

    // 计数和改名走同一张输入清单，区别是回调要拿到什么。以 r3 = add r2, 3 为例：
    //   Operand*  input：拿到指针的副本，可查看 r2。给副本赋值只改变副本。
    //   Operand*& input：拿到原指针的引用，input 此时就是加法指令里的 lhs 这个位置。
    //                     令 input = getImmeI32Operand(4)，原指令就变为 r3 = add 4, 3。
    // 这里换的是“这条指令读哪个值”，其他指令仍可使用原来的 r2。要改全函数见 Replacements::apply。
    // 同一个值出现在两个位置就访问两次，例如 square = number * number。
    template <typename Visit>
    void forEachUse(Instruction* instruction, Visit visit)
    {
        // opcode 是指令种类。先从它确定具体类，再用 static_cast 读该类才有的字段。
        // 第一次看 switch，可只跟 LOAD、STORE、末尾的算术指令和 RET，正好走完 straight。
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
                // 参数按 (类型, 操作数) 存放。call i32 @choose(i32 1) 的这一次 visit 取得 1。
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
                // &table[i] 同时用到 table 的起始地址和 i。读 table[i] 还得另有一条 load。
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

    // 调用方的判断函数（predicate）返回 true，表示这条指令的作用已处理完，可以销毁。
    // output 分隔“已保留的前缀”和“待填的位置”。读指针每步前进，写指针只在保留时前进：
    //   [甲, 乙, 丙]  读甲，保留甲；读乙，delete 乙，output 留在第 2 格。
    //   [甲, 丙, 丙]  读丙，把丙的指针填进第 2 格；现在 output 指向第 3 格。
    //   [甲, 丙]      erase 截去多余的指针。丙对象仍由块持有，在这里共保留一份。
    // 整块只需顺序读写一趟。外提等“换位置还要用”的指令则由原块交给新块保管。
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

    // 替换表只属于当前函数：substitutes[2] 记录“以后读 r2 就改用谁”，空格表示保留原名。
    // 对照 straight：add(r2, 4) 登记替换关系，resolve(r2) 查到常数 4，apply 把它填进加法。
    // 这里的 add 是“登记一条记录”，和 IR 中表示加法的 add 是两件事。
    // 先登记，再统一改写使用处，连先遇到循环头、后得到循环末尾答案的情况也能处理。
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
