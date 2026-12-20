#include <middleend/pass/remove_unused_definitions.h>
#include <middleend/pass/instruction_operands.h>
#include <utility>
#include <vector>

namespace ME
{
    namespace
    {
        // 在静态单赋值形式（Static Single Assignment）中，每个虚拟寄存器只有一处定义。
        // 写出它的指令叫定义（definition），读它的每个位置叫使用（use）。
        // 例如 product = sum * sum 定义一次 product，却使用了两次 sum。
        struct RegisterUsage
        {
            Instruction* removableDefinition = nullptr;
            size_t       useCount            = 0;
        };
    }  // namespace

    void RemoveUnusedDefinitionsPass::runOnFunction(Function& function)
    {
        // 第一步：统计整个函数。后继块也能用到当前块的值，循环头甚至会读取
        // 来自循环体末尾的回边结果；在看完所有块之前，零次使用只是暂时的。
        std::vector<RegisterUsage> registers(function.getMaxReg() + 1);
        for (const std::pair<const size_t, Block*>& blockEntry : function.blocks)
        {
            for (Instruction* instruction : blockEntry.second->insts)
            {
                forEachUse(instruction, [&](Operand* input) -> void {
                    if (input->getType() == OperandType::REG) ++registers[input->getRegNum()].useCount;
                });

                // store、分支、返回没有结果寄存器；call 即使产生了结果也可能改变外界。
                // 例如 getint() 的返回值无人使用，读走输入的动作仍会影响下一次读入。
                // 因此它们只贡献使用次数，自身永远不会被放入删除队列。
                Operand* result = resultOf(instruction);
                if (result && instruction->opcode != Operator::CALL)
                    registers[result->getRegNum()].removableDefinition = instruction;
            }
        }

        // 第二步：从无人使用的结果向前追溯。假设只有 product 读取 sum，
        // 而 product 的结果无人使用。划掉乘法后，sum 的使用次数从 2 变成 0，
        // 于是计算 sum 的加法也可以划掉。这就是工作表（worklist）的用途：
        // 每次只检查刚刚受到影响的输入，无须为了删除一条指令再扫描整个函数。
        std::vector<Instruction*> pending;
        for (const RegisterUsage& usage : registers)
            if (usage.removableDefinition && usage.useCount == 0) pending.push_back(usage.removableDefinition);
        if (pending.empty()) return;

        while (!pending.empty())
        {
            Instruction* unused = pending.back();
            pending.pop_back();
            forEachUse(unused, [&](Operand* input) -> void {
                if (input->getType() != OperandType::REG) return;
                RegisterUsage& usage = registers[input->getRegNum()];
                --usage.useCount;
                // 计数只减不增，恰好减到零的那次负责入队，每条指令最多处理一次。
                if (usage.useCount == 0 && usage.removableDefinition) pending.push_back(usage.removableDefinition);
            });
        }

        // 这里的删除标准是“没有使用者”。例如循环头的 φ 和循环体的加法若相互
        // 引用，它们的计数都大于零；判断整个循环是否多余属于另一类优化。
        // 第三步：集中释放指令，避免每删一条就搬移后面的所有指令。
        for (const std::pair<const size_t, Block*>& blockEntry : function.blocks)
        {
            eraseInstructionsIf(*blockEntry.second, [&](Instruction* instruction) -> bool {
                Operand* result = resultOf(instruction);
                if (!result) return false;
                const RegisterUsage& usage = registers[result->getRegNum()];
                return usage.removableDefinition && usage.useCount == 0;
            });
        }
    }
}  // namespace ME
