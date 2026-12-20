#include <middleend/module/ir_module.h>
#include <middleend/pass/analysis/dominance_information.h>
#include <middleend/pass/memory_to_register.h>
#include <middleend/pass/optimize.h>

namespace
{
    using namespace ME;

    Operand* newRegister(Function& function) { return getRegOperand(function.getNewRegId()); }

    // 构造前端平时会主动避开的情况：有一条跳转后还有指令，有一个不可达前驱，
    // 还有两个标量中只有一个能提升，另一个的地址作为实参传给了 getarray。
    void checkSparseGraphAndEscapingAddress()
    {
        Module module;
        module.funcDecls.push_back(new FuncDeclInst(DataType::I32, "getarray", {DataType::PTR}));
        Function* function = new Function(new FuncDefInst(DataType::I32, "choose"));
        module.functions.push_back(function);
        Operand* condition = newRegister(*function);
        function->funcDef->argRegs.emplace_back(DataType::I1, condition);
        Block*   entry            = function->createBlock();
        Block*   unreachable      = function->createBlock();
        Block*   taken            = function->createBlock();
        Block*   join             = function->createBlock();
        Operand* entryLabel       = getLabelOperand(entry->blockId);
        Operand* takenLabel       = getLabelOperand(taken->blockId);
        Operand* joinLabel        = getLabelOperand(join->blockId);
        Operand* unreachableLabel = getLabelOperand(unreachable->blockId);

        Operand* slot    = newRegister(*function);
        Operand* address = newRegister(*function);
        Operand* length  = newRegister(*function);
        entry->insert(new AllocaInst(DataType::I32, slot));
        entry->insert(new AllocaInst(DataType::I32, address));
        entry->insert(new StoreInst(DataType::I32, getImmeI32Operand(4), slot));
        entry->insert(new LoadInst(DataType::I32, slot, length));
        Operand*    bufferAddress = newRegister(*function);
        AllocaInst* buffer        = new AllocaInst(DataType::I32, bufferAddress);
        buffer->elementCount      = length;
        entry->insert(buffer);
        entry->insert(new CallInst(DataType::I32, "getarray", {{DataType::PTR, buffer->res}}, newRegister(*function)));
        entry->insert(new CallInst(DataType::I32, "getarray", {{DataType::PTR, address}}, newRegister(*function)));
        entry->insert(new BrCondInst(condition, takenLabel, joinLabel));
        entry->insert(new RetInst(DataType::I32, getImmeI32Operand(99)));

        unreachable->insert(new BrUncondInst(joinLabel));
        taken->insert(new StoreInst(DataType::I32, getImmeI32Operand(8), slot));
        taken->insert(new BrUncondInst(joinLabel));
        Operand* originalResult = newRegister(*function);
        PhiInst* original       = new PhiInst(DataType::I32, originalResult);
        original->addIncoming(getImmeI32Operand(1), entryLabel);
        original->addIncoming(getImmeI32Operand(2), takenLabel);
        original->addIncoming(getImmeI32Operand(3), unreachableLabel);
        join->insert(original);
        Operand* value = newRegister(*function);
        Operand* input = newRegister(*function);
        Operand* sum   = newRegister(*function);
        Operand* total = newRegister(*function);
        join->insert(new LoadInst(DataType::I32, slot, value));
        join->insert(new LoadInst(DataType::I32, address, input));
        join->insert(new ArithmeticInst(Operator::ADD, DataType::I32, original->res, value, sum));
        join->insert(new ArithmeticInst(Operator::ADD, DataType::I32, sum, input, total));
        join->insert(new RetInst(DataType::I32, total));

        const Analysis::ControlFlowGraph* before = Analysis::analysisManager.get<Analysis::ControlFlowGraph>(*function);
        ASSERT(before->predecessors[join->blockId].size() == 3 && before->postorder.size() == 3);
        optimize(module, 0);
        ASSERT(function->blocks.size() == 4 && entry->insts.back()->opcode == Operator::RET);
        optimize(module, 1);
        const Analysis::ControlFlowGraph* after = Analysis::analysisManager.get<Analysis::ControlFlowGraph>(*function);
        ASSERT(!after->hasReachableCycle);
        ASSERT(function->blocks.size() == 3 && after->predecessors[join->blockId].size() == 2);
        ASSERT(entry->insts.back()->opcode == Operator::BR_COND);
        size_t allocations = 0;
        size_t loads       = 0;
        size_t merges      = 0;
        for (const std::pair<const size_t, Block*>& block : function->blocks)
        {
            for (Instruction* instruction : block.second->insts)
            {
                if (instruction->opcode == Operator::ALLOCA)
                {
                    const AllocaInst* allocation = static_cast<AllocaInst*>(instruction);
                    ASSERT(allocation->res == address ||
                           (allocation->res == bufferAddress && allocation->elementCount == getImmeI32Operand(4)));
                    ++allocations;
                }
                if (instruction->opcode == Operator::LOAD) ++loads;
                if (instruction->opcode != Operator::PHI) continue;
                const PhiInst*                      merge  = static_cast<PhiInst*>(instruction);
                const std::map<Operand*, Operand*>& inputs = merge->incomingVals;
                const int                           scale  = merge->res == originalResult ? 1 : 4;
                ASSERT(inputs.size() == 2 && inputs.at(entryLabel) == getImmeI32Operand(scale) &&
                       inputs.at(takenLabel) == getImmeI32Operand(2 * scale));
                ++merges;
            }
        }
        ASSERT(allocations == 2 && loads == 1 && merges == 2);
    }

    // 所有读写都在同一个块，但先读后写且有一条指向自己的回边，第二轮必须读到第一轮的写入。
    void checkReadBeforeWriteOnSelfLoop()
    {
        Function function(new FuncDefInst(DataType::I32, "countTwice"));
        Block*   entry     = function.createBlock();
        Block*   body      = function.createBlock();
        Block*   finish    = function.createBlock();
        Operand* address   = newRegister(function);
        Operand* current   = newRegister(function);
        Operand* next      = newRegister(function);
        Operand* condition = newRegister(function);
        entry->insert(new AllocaInst(DataType::I32, address));
        entry->insert(new BrUncondInst(getLabelOperand(body->blockId)));
        body->insert(new LoadInst(DataType::I32, address, current));
        ArithmeticInst* update = new ArithmeticInst(Operator::ADD, DataType::I32, current, getImmeI32Operand(1), next);
        body->insert(update);
        body->insert(new StoreInst(DataType::I32, next, address));
        body->insert(new IcmpInst(DataType::I32, ICmpOp::SLT, next, getImmeI32Operand(2), condition));
        body->insert(new BrCondInst(condition, getLabelOperand(body->blockId), getLabelOperand(finish->blockId)));
        finish->insert(new RetInst(DataType::I32, next));

        MemoryToRegisterPass().runOnFunction(function);
        ASSERT(body->insts.size() == 4 && body->insts.front()->opcode == Operator::PHI);
        const PhiInst& merge = *static_cast<PhiInst*>(body->insts.front());
        ASSERT(merge.incomingVals.at(getLabelOperand(entry->blockId)) == getImmeI32Operand(0));
        ASSERT(merge.incomingVals.at(getLabelOperand(body->blockId)) == next);
        ASSERT(update->lhs == merge.res);
    }
}  // namespace

int main()
{
    checkSparseGraphAndEscapingAddress();
    checkReadBeforeWriteOnSelfLoop();
}
