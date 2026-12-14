#include <middleend/module/ir_module.h>
#include <middleend/pass/analysis/dominfo.h>
#include <middleend/pass/optimize.h>

// Exercise IR that the source visitor already avoids: an escaped scalar,
// a dead predecessor of a live PHI and an instruction after a terminator.
int main()
{
    using namespace ME;
    using D = DataType;

    Module module;
    module.funcDecls.push_back(new FuncDeclInst(D::I32, "getarray", {D::PTR}));
    auto* f = new Function(new FuncDefInst(D::I32, "choose"));
    module.functions.push_back(f);
    auto reg = [&]() { return getRegOperand(f->getNewRegId()); };
    auto imm = [](int x) { return getImmeI32Operand(x); };

    auto* condition = reg();
    f->funcDef->argRegs.emplace_back(D::I1, condition);
    auto* entry = f->createBlock();
    auto* dead  = f->createBlock();
    auto* left  = f->createBlock();
    auto* join  = f->createBlock();
    auto* start = getLabelOperand(entry->blockId);
    auto* taken = getLabelOperand(left->blockId);
    auto* end   = getLabelOperand(join->blockId);
    auto* stale = getLabelOperand(dead->blockId);

    auto* slot    = reg();
    auto* address = reg();
    auto* length  = reg();
    entry->insert(new AllocaInst(D::I32, slot));
    entry->insert(new AllocaInst(D::I32, address));
    entry->insert(new StoreInst(D::I32, imm(4), slot));
    entry->insert(new LoadInst(D::I32, slot, length));
    auto* bufferReg      = reg();
    auto* buffer         = new AllocaInst(D::I32, bufferReg);
    buffer->elementCount = length;
    entry->insert(buffer);
    entry->insert(new CallInst(D::I32, "getarray", {{D::PTR, buffer->res}}, reg()));
    entry->insert(new CallInst(D::I32, "getarray", {{D::PTR, address}}, reg()));
    entry->insert(new BrCondInst(condition, taken, end));
    entry->insert(new RetInst(D::I32, imm(99)));

    dead->insert(new BrUncondInst(end));
    left->insert(new StoreInst(D::I32, imm(8), slot));
    left->insert(new BrUncondInst(end));
    auto* originalReg = reg();
    auto* original    = new PhiInst(D::I32, originalReg);
    original->addIncoming(imm(1), start);
    original->addIncoming(imm(2), taken);
    original->addIncoming(imm(3), stale);
    join->insert(original);
    auto* value = reg();
    auto* input = reg();
    auto* sum   = reg();
    auto* total = reg();
    join->insert(new LoadInst(D::I32, slot, value));
    join->insert(new LoadInst(D::I32, address, input));
    join->insert(new ArithmeticInst(Operator::ADD, D::I32, original->res, value, sum));
    join->insert(new ArithmeticInst(Operator::ADD, D::I32, sum, input, total));
    join->insert(new RetInst(D::I32, total));

    auto* before = Analysis::AM.get<Analysis::CFG>(*f);
    ASSERT(before->invG_id[join->blockId].size() == 3 && before->postorder.size() == 3);
    optimize(module, 0);
    ASSERT(f->blocks.size() == 4 && entry->insts.back()->opcode == Operator::RET);
    optimize(module, 1);
    auto* after = Analysis::AM.get<Analysis::CFG>(*f);
    ASSERT(f->blocks.size() == 3 && after->invG_id[join->blockId].size() == 2);
    ASSERT(entry->insts.back()->opcode == Operator::BR_COND);
    int allocations = 0, loads = 0, phis = 0;
    for (auto& [id, block] : f->blocks)
    {
        for (auto* inst : block->insts)
        {
            if (inst->opcode == Operator::ALLOCA)
            {
                auto* alloc = static_cast<AllocaInst*>(inst);
                ASSERT(alloc->res == address || (alloc->res == bufferReg && alloc->elementCount == imm(4)));
                ++allocations;
            }
            loads += inst->opcode == Operator::LOAD;
            if (inst->opcode != Operator::PHI) continue;
            auto*       phi    = static_cast<PhiInst*>(inst);
            const auto& inputs = phi->incomingVals;
            int         scale  = phi->res == originalReg ? 1 : 4;
            ASSERT(inputs.size() == 2 && inputs.at(start) == imm(scale) && inputs.at(taken) == imm(2 * scale));
            ++phis;
        }
    }
    ASSERT(allocations == 2 && loads == 1 && phis == 2);
}
