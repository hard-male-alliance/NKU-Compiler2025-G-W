#include <middleend/pass/remove_unused_definitions.h>
#include <middleend/pass/instruction_operands.h>
#include <utility>
#include <vector>

namespace ME
{
    namespace
    {
        // 在静态单赋值形式（Static Single Assignment，SSA）中，每个虚拟寄存器只有一处定义。
        // 写出它的指令叫定义（definition），读它的每个位置叫使用（use）。
        // 例如 product = sum * sum 定义一次 product，却使用了两次 sum。
        // 即使这行在循环中执行了一百遍，代码上读 sum 的位置也仍是两个。
        struct RegisterUsage
        {
            Instruction* removableDefinition = nullptr;  // 负责算出这个值且允许删除的指令；空表示保留。
            size_t       useCount            = 0;        // 仍然保留的指令里，有几处读取这个值？
        };
    }  // namespace

    void RemoveUnusedDefinitionsPass::runOnFunction(Function& function)
    {
        // 跟着 examples/lab4_basics.sy 的 choose 做一遍。内存提升已把写 discarded 的
        // store 去掉，算出待写值的两条指令还留着。简写 Block3（括号标出寄存器名）：
        //   x       = phi([1, Block1], [2, Block2])   (%reg_11)
        //   t       = x + 10                          (%reg_8)
        //   product = t * 3                           (%reg_9)
        //   return x
        // 若直接在提升前数，store 还会读 product，这条无用的计算链就藏在写操作后面。

        // 第一步：统计整个函数。后继块也能用到当前块的值，循环头甚至会读取
        // 来自循环体末尾的回边结果；在看完所有块之前，零次使用只是暂时的。
        // 用编号直接查表，%reg_11 的记录在 registers[11]，所以数组要容下最大编号本身。
        std::vector<RegisterUsage> registers(function.getMaxReg() + 1);
        for (const std::pair<const size_t, Block*>& blockEntry : function.blocks)
        {
            for (Instruction* instruction : blockEntry.second->insts)
            {
                // forEachUse 对每个输入位置调用一次下面的计数动作。常数 10、3 直接写在
                // 指令里，背后没有“算出 10、3 的指令”需要追查；这里只为寄存器计数。
                forEachUse(instruction, [&](Operand* input) -> void {
                    if (input->getType() == OperandType::REG) ++registers[input->getRegNum()].useCount;
                });

                // store、分支、返回没有结果寄存器；call 即使产生了结果也可能改变外界。
                // 例如 getint() 的返回值无人使用，读走输入的动作仍会影响下一次读入。
                // 因此它们只贡献使用次数，自身永远不会进待删表。函数形参也可以被读，
                // 它的来源是调用者，在本函数的块里找不到对应的可删指令。
                Operand* result = resultOf(instruction);
                if (result && instruction->opcode != Operator::CALL)
                    registers[result->getRegNum()].removableDefinition = instruction;
            }
        }

        // 第二步：把已知可删、还没划掉的指令放进工作表（worklist）pending。
        // 每划掉一条，就按它的每个寄存器输入位置扣掉一次使用。给 choose 的三个值记账：
        //                        x   t   product    pending（用结果名代表对应指令）
        //   刚统计完             2   1      0       [product]    加法和 return 都读 x
        //   划掉 product = t*3   2   0      0       [t]          t 的最后一次使用消失
        //   划掉 t = x+10        1   0      0       []           return 仍要读 x，保留 φ
        // 只检查受影响的输入，就能逐层发现更多可删的指令，无须反复扫整个函数。
        std::vector<Instruction*> pending;
        for (const RegisterUsage& usage : registers)
            if (usage.removableDefinition && usage.useCount == 0) pending.push_back(usage.removableDefinition);
        if (pending.empty()) return;

        while (!pending.empty())
        {
            // 此处“划掉”只更新表，后面还要从指令对象里取出所有输入。
            Instruction* unused = pending.back();
            pending.pop_back();
            forEachUse(unused, [&](Operand* input) -> void {
                if (input->getType() != OperandType::REG) return;
                RegisterUsage& usage = registers[input->getRegNum()];
                --usage.useCount;
                // 若换成 product = t * t，两次访问和统计时一一对应，t 的计数走 2 → 1 → 0。
                // 计数只减不增，恰好减到零的那次负责入表，每条指令最多处理一次。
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
