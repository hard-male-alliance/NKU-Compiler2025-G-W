#include <middleend/module/ir_module.h>
#include <middleend/pass/analysis/dominance_information.h>
#include <middleend/pass/analysis/natural_loop.h>
#include <middleend/pass/instruction_operands.h>
#include <middleend/pass/memory_to_register.h>
#include <middleend/pass/optimize.h>

namespace
{
    using namespace ME;

    // 这里直接搭中间表示（intermediate representation，IR）。每次 createBlock 画一个点，
    // insert 往点里添一条指令，Br...Inst 画跳转箭头。ASSERT 写明改写后应该还能看见什么。
    // 初读时先看最短的 checkReadBeforeWriteOnSelfLoop，再看另外两个怎样让多个步骤配合。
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
        // 这里手搭的函数也叫 choose，特意在 examples/lab4_basics.sy 的两条来路之外加一条：
        //   entry(0) → taken(2) → join(3)，entry 也能直达 join。
        //   unreachable(1) → join(3)，从 entry 走不到 1。初始有三条入边，只有两条能带来值。
        Block*   entry            = function->createBlock();
        Block*   unreachable      = function->createBlock();
        Block*   taken            = function->createBlock();
        Block*   join             = function->createBlock();
        Operand* entryLabel       = getLabelOperand(entry->blockId);
        Operand* takenLabel       = getLabelOperand(taken->blockId);
        Operand* joinLabel        = getLabelOperand(join->blockId);
        Operand* unreachableLabel = getLabelOperand(unreachable->blockId);

        // 跟三个分配走：slot 只被直接读写；address 交给 getarray，调用能改写它；
        // buffer 的长度来自读取 slot。提升后，slot 消失，buffer 还在，长度改成直接使用 4。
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
                // 在同一个 join 核对两条 φ：手搭的那条去掉不可达来路后选 1 或 2；
                // 内存提升为 slot 新加的那条选 4 或 8。用 scale 把两组答案写在一起。
                const int                           scale  = merge->res == originalResult ? 1 : 4;
                ASSERT(inputs.size() == 2 && inputs.at(entryLabel) == getImmeI32Operand(scale) &&
                       inputs.at(takenLabel) == getImmeI32Operand(2 * scale));
                ++merges;
            }
        }
        ASSERT(allocations == 2 && loads == 1 && merges == 2);
    }

    // 所有读写都在同一个块，但先读后写且有一条指向自己的回边，第二轮必须读到第一轮的写入。
    //   entry → body；body 算 next = current + 1，若 next < 2 就回到 body，否则去 finish。
    // 这份手搭 IR 特意省去第一次写入，检验本项目内存提升所选的零初值。沿两条边手算 φ：
    //   来自 entry：current = 0，next = 1，继续；来自 body：current = 1，next = 2，返回。
    // 若把每轮开头的 load 都替换为 0，next 就永远是 1。这是判断同块特例要看顺序的原因。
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

    // 两条入口边分别令 index 从 2 或 5 开始。循环体用未给出长度的数组形参，
    // 外提需要先选初值、判断是否进入，再读取。这会同时改动控制流和循环头的 φ。
    // 想象 limit = 4：从 2 开始会累加 2 * source[0] 和 3 * source[0]，从 5 开始则直接返回 0。
    // 两种路径共用同一个循环头，选完初值才能决定这次能不能读 source[0]。
    void checkMultipleEntriesAndGuard()
    {
        Module    module;
        Function* function = new Function(new FuncDefInst(DataType::I32, "weightedSum"));
        module.functions.push_back(function);
        Operand* chooseFirst       = newRegister(*function);
        Operand* limit             = newRegister(*function);
        Operand* source            = newRegister(*function);
        function->funcDef->argRegs = {{DataType::I1, chooseFirst}, {DataType::I32, limit}, {DataType::PTR, source}};
        Block*   entry             = function->createBlock();
        Block*   alternate         = function->createBlock();
        Block*   header            = function->createBlock();
        Block*   body              = function->createBlock();
        Block*   finish            = function->createBlock();
        Operand* headerLabel       = getLabelOperand(header->blockId);
        Operand* bodyLabel         = getLabelOperand(body->blockId);
        entry->insert(new BrCondInst(chooseFirst, headerLabel, getLabelOperand(alternate->blockId)));
        alternate->insert(new BrUncondInst(headerLabel));
        Operand* index      = newRegister(*function);
        Operand* total      = newRegister(*function);
        Operand* nextIndex  = newRegister(*function);
        Operand* nextTotal  = newRegister(*function);
        PhiInst* indexMerge = new PhiInst(DataType::I32, index);
        PhiInst* totalMerge = new PhiInst(DataType::I32, total);
        indexMerge->addIncoming(getImmeI32Operand(2), getLabelOperand(entry->blockId));
        indexMerge->addIncoming(getImmeI32Operand(5), getLabelOperand(alternate->blockId));
        indexMerge->addIncoming(nextIndex, bodyLabel);
        totalMerge->addIncoming(getImmeI32Operand(0), getLabelOperand(entry->blockId));
        totalMerge->addIncoming(getImmeI32Operand(0), getLabelOperand(alternate->blockId));
        totalMerge->addIncoming(nextTotal, bodyLabel);
        header->insert(indexMerge);
        header->insert(totalMerge);
        Operand* done = newRegister(*function);
        header->insert(new IcmpInst(DataType::I32, ICmpOp::SGE, index, limit, done));
        // 故意让“假”这一边指向循环体，检查复制初始判断时是否也保留了方向。
        header->insert(new BrCondInst(done, getLabelOperand(finish->blockId), bodyLabel));
        Operand* factor  = newRegister(*function);
        Operand* product = newRegister(*function);
        body->insert(new LoadInst(DataType::I32, source, factor));
        body->insert(new ArithmeticInst(Operator::MUL, DataType::I32, index, factor, product));
        body->insert(new ArithmeticInst(Operator::ADD, DataType::I32, total, product, nextTotal));
        body->insert(new ArithmeticInst(Operator::ADD, DataType::I32, index, getImmeI32Operand(1), nextIndex));
        body->insert(new BrUncondInst(headerLabel));
        finish->insert(new RetInst(DataType::I32, total));

        // 改写后：entry 和 alternate 把初值交给 before，before 做第一次 index >= limit 判断。
        // 为真就直接去 join；为假要经过 work 读出系数。join 是此时唯一从外部跳到 header 的块。
        // 外提使系数固定，强度削弱接着给 product 建立递推；下面从实际的跳转目标找这些块。
        optimize(module, 2);
        const std::vector<Analysis::NaturalLoop> loops = Analysis::findNaturalLoops(*function);
        ASSERT(loops.size() == 1 && loops.front().entries.size() == 1);
        const Block&   join      = *loops.front().entries.front();
        const Operand* joinLabel = getLabelOperand(join.blockId);
        ASSERT(indexMerge->incomingVals.size() == 2 && indexMerge->incomingVals.at(bodyLabel) == nextIndex);
        const BrCondInst& initialChoice = *static_cast<BrCondInst*>(entry->insts.back());
        const Block&      before        = *function->getBlock(labelNumber(initialChoice.trueTar));
        ASSERT(before.insts.back()->opcode == Operator::BR_COND);
        const BrCondInst& guard = *static_cast<BrCondInst*>(before.insts.back());
        ASSERT(guard.trueTar == joinLabel);
        const Block& work = *function->getBlock(labelNumber(guard.falseTar));
        ASSERT(work.insts.front()->opcode == Operator::LOAD);
        const Analysis::ControlFlowGraph& graph = *Analysis::analysisManager.get<Analysis::ControlFlowGraph>(*function);
        ASSERT(graph.hasReachableCycle);
        bool foundProduct = false;
        for (const std::pair<const size_t, Block*>& block : function->blocks)
        {
            for (Instruction* instruction : block.second->insts)
            {
                if (block.second == body)
                    ASSERT(instruction->opcode != Operator::MUL && instruction->opcode != Operator::LOAD);
                if (instruction->opcode != Operator::PHI) continue;
                const PhiInst& merge = *static_cast<PhiInst*>(instruction);
                // 每条进入该块的边都要有一项，也只能有一项。
                ASSERT(merge.incomingVals.size() == graph.predecessors[block.first].size());
                for (size_t predecessor : graph.predecessors[block.first])
                    ASSERT(merge.incomingVals.count(getLabelOperand(predecessor)) == 1);
                if (merge.res == product) foundProduct = block.second == header;
            }
        }
        ASSERT(foundProduct);
    }
}  // namespace

int main()
{
    checkSparseGraphAndEscapingAddress();
    checkReadBeforeWriteOnSelfLoop();
    checkMultipleEntriesAndGuard();
}
