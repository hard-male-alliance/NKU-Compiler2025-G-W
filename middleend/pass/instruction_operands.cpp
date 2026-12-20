#include <middleend/pass/instruction_operands.h>
#include <cstdint>

namespace ME
{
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

    // 这些运算的结果由输入决定。算出 array[index] 的地址属于此类，
    // 读取地址中的内容却还取决于之前写入了什么。除法虽然也在本表中，
    // 提前执行它之前仍须考虑除数为零的情况。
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
        if (bits <= INT32_MAX) return static_cast<int>(bits);
        return static_cast<int>(static_cast<int64_t>(bits) - (int64_t{1} << 32));
    }

    // 只找写出的虚拟寄存器。尤其要区分 ret 的 res（交给调用者的输入值）
    // 和 call 的 res（调用产生的新值）。返回空指针表示这条指令没有定义新值。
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
        substitute = resolve(substitute);
        if (original == substitute) return;
        const size_t registerNumber = original->getRegNum();
        if (substitutes.size() <= registerNumber) substitutes.resize(registerNumber + 1);
        substitutes[registerNumber] = substitute;
    }

    Operand* Replacements::resolve(Operand* value)
    {
        // 例：先记下甲→乙，稍后才发现乙→丙。查甲时须沿箭头一直走到丙。
        // 把刚走过的两步压成一步（path halving），下一次查询就能直接跳到丙。
        while (value && value->getType() == OperandType::REG)
        {
            const size_t registerNumber = value->getRegNum();
            if (registerNumber >= substitutes.size() || !substitutes[registerNumber]) break;
            Operand*& next = substitutes[registerNumber];
            if (next->getType() != OperandType::REG) return next;
            const size_t nextNumber = next->getRegNum();
            if (nextNumber >= substitutes.size() || !substitutes[nextNumber]) return next;
            next  = substitutes[nextNumber];
            value = next;
        }
        return value;
    }

    void Replacements::apply(Function& function)
    {
        if (substitutes.empty()) return;
        for (const std::pair<const size_t, Block*>& blockEntry : function.blocks)
            for (Instruction* instruction : blockEntry.second->insts)
                forEachUse(instruction, [&](Operand*& input) -> void { input = resolve(input); });
    }
}  // namespace ME
