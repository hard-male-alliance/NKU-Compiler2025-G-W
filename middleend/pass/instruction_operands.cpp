#include <middleend/pass/instruction_operands.h>
#include <cstdint>

namespace ME
{
    // ArithmeticInst 共用一套字段 lhs、rhs、res。这里按操作码回答“能按这种格式读吗？”
    // 例如整数 ADD 和浮点 FADD 都有两个输入、一个结果；具体怎样算仍由操作码决定。
    bool isArithmetic(Operator operation)
    {
        switch (operation)
        {
            case Operator::ADD:
            case Operator::SUB:
            case Operator::MUL:
            case Operator::DIV:
            case Operator::MOD:
            case Operator::FADD:
            case Operator::FSUB:
            case Operator::FMUL:
            case Operator::FDIV:
            case Operator::BITXOR:
            case Operator::BITAND:
            case Operator::SHL:
            case Operator::ASHR:
            case Operator::LSHR: return true;
            default: return false;
        }
    }

    // 在这一组标量运算（scalar operation）里，写出操作、类型和各输入就能描述这个计算。
    // 想象先求 &array[i]，再执行 array[i] = 9，之后再求 &array[i]。两次地址计算可以共用，
    // 而写入前后的 load 可能读到两个不同的数。因此公共子表达式删除会查 GEP，把 load 留给内存分析。
    // “复用已经算过的值”和“把计算提前”也有区别：若 a / b 原来只在 b != 0 时才算，
    // 把除法移到判断之前就需要另查执行条件。见 loop_invariant_code_motion.cpp。
    bool isScalarOperation(const Instruction* instruction)
    {
        switch (instruction->opcode)
        {
            case Operator::ICMP:
            case Operator::FCMP:
            case Operator::GETELEMENTPTR:
            case Operator::FPTOSI:
            case Operator::SITOFP:
            case Operator::ZEXT: return true;
            default: return isArithmetic(instruction->opcode);
        }
    }

    int calculateInteger(Operator operation, int left, int right)
    {
        // 中间代码的普通 i32 加减乘只保留低 32 位。先用无符号数按模 2^32 运算，
        // 即使中间值超出有符号数的范围，编译器自身也能得到和目标机相同的低 32 位。
        // 例如 0xffffffff 作为无符号数是 4294967295，作为有符号数则是 -1。
        const uint32_t first  = static_cast<uint32_t>(left);
        const uint32_t second = static_cast<uint32_t>(right);
        uint32_t       bits;
        switch (operation)
        {
            case Operator::ADD: bits = first + second; break;
            case Operator::SUB: bits = first - second; break;
            case Operator::MUL: bits = first * second; break;
            default: ERROR("Expected integer addition, subtraction or multiplication");
        }
        // 高位为 1 时，把 [2^31, 2^32 - 1] 平移到 [-2^31, -1]。用 64 位容纳中间的 2^32。
        if (bits <= INT32_MAX) return static_cast<int>(bits);
        return static_cast<int>(static_cast<int64_t>(bits) - (int64_t{1} << 32));
    }

    // 在 .ll 中找等号左边的虚拟寄存器（virtual register）。字段名只是线索：
    //   r = call i32 @straight()  → CallInst::res 是新结果 r；call void @putint(...) 的 res 为空。
    //   ret i32 r                 → RetInst::res 是交给调用者的输入 r，计数时由 forEachUse 读取。
    //   store i32 4, ptr p        → 改变 p 指向的内容，p 这个名字本身仍代表原先的地址。
    // 返回 nullptr 表示这里没有产生新名字；一条指令是否有副作用（side effect）要另外判断。
    Operand* resultOf(const Instruction* instruction)
    {
        switch (instruction->opcode)
        {
            case Operator::LOAD: return static_cast<const LoadInst*>(instruction)->res;
            case Operator::ICMP: return static_cast<const IcmpInst*>(instruction)->res;
            case Operator::FCMP: return static_cast<const FcmpInst*>(instruction)->res;
            case Operator::ALLOCA: return static_cast<const AllocaInst*>(instruction)->res;
            case Operator::CALL: return static_cast<const CallInst*>(instruction)->res;
            case Operator::GETELEMENTPTR: return static_cast<const GEPInst*>(instruction)->res;
            case Operator::FPTOSI: return static_cast<const FP2SIInst*>(instruction)->dest;
            case Operator::SITOFP: return static_cast<const SI2FPInst*>(instruction)->dest;
            case Operator::ZEXT: return static_cast<const ZextInst*>(instruction)->dest;
            case Operator::PHI: return static_cast<const PhiInst*>(instruction)->res;
            default:
                if (isArithmetic(instruction->opcode)) return static_cast<const ArithmeticInst*>(instruction)->res;
                return nullptr;
        }
    }

    void Replacements::add(Operand* original, Operand* substitute)
    {
        // 键必须是待替换的寄存器，值可以是另一个寄存器或常数。先追到当前所知的终点：
        // 表中已有 r2 → r1，此时登记 r1 → r2 实际就是 r1 → r1。保留 r1 为终点即可。
        // OperandFactory 共享同一名字的对象，所以这里比较指针就能识别它。
        substitute = resolve(substitute);
        if (original == substitute) return;
        const size_t registerNumber = original->getRegNum();
        // 下标直接用编号。第一次遇到 r7 至少要有 8 格，resize 会将新增的指针初始化为空。
        if (substitutes.size() <= registerNumber) substitutes.resize(registerNumber + 1);
        substitutes[registerNumber] = substitute;
    }

    Operand* Replacements::resolve(Operand* value)
    {
        // 例：先记下 r7 → r5，稍后才发现 r5 → 4。查 r7 要一直走到常数 4。
        // 如果查到的是常数，或当前寄存器还没有替换记录，它就是这次查询的终点。
        while (value && value->getType() == OperandType::REG)
        {
            const size_t registerNumber = value->getRegNum();
            if (registerNumber >= substitutes.size() || !substitutes[registerNumber]) break;
            Operand*& next = substitutes[registerNumber];
            if (next->getType() != OperandType::REG) return next;
            const size_t nextNumber = next->getRegNum();
            if (nextNumber >= substitutes.size() || !substitutes[nextNumber]) return next;
            // 路径折半（path halving）：这里 next 是表格中那一格的引用。第一句把 r7 的
            // 箭头改成直达 4，第二句让本次查询也前进到 4。长链每次跨两步，后续查询也受益。
            next  = substitutes[nextNumber];
            value = next;
        }
        return value;
    }

    void Replacements::apply(Function& function)
    {
        // 顺着“函数 → 块 → 指令 → 每个输入”走一遍。对 straight 而言，刚删掉两条 load，
        // 加法和返回指令还写着旧名字。这一趟让 add 的左输入从 r2 变 4，ret 的输入从 r4 变 r3。
        // 赋给 input 就改写了原指令里的指针；指令自己的结果名、跳转目标和 φ 的前驱标签都保留。
        if (substitutes.empty()) return;
        for (const std::pair<const size_t, Block*>& blockEntry : function.blocks)
            for (Instruction* instruction : blockEntry.second->insts)
                forEachUse(instruction, [&](Operand*& input) -> void { input = resolve(input); });
    }
}  // namespace ME
