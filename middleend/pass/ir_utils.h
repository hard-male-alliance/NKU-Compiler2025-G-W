#ifndef SYSY_PASS_IR_UTILS_H
#define SYSY_PASS_IR_UTILS_H

#include <middleend/module/ir_function.h>

namespace ME
{
    inline size_t labelId(Operand* label) { return static_cast<LabelOperand*>(label)->lnum; }

    template <class F>
    void forEachTarget(Instruction* inst, F visit)
    {
        if (inst->opcode == Operator::BR_UNCOND) visit(static_cast<BrUncondInst*>(inst)->target);
        if (inst->opcode != Operator::BR_COND) return;
        auto* br = static_cast<BrCondInst*>(inst);
        visit(br->trueTar);
        visit(br->falseTar);
    }

    bool         isArithmetic(Operator op);
    bool         isScalarOp(Instruction* inst);
    Operand*     resultOf(Instruction* inst);
    Instruction* cloneInstruction(Instruction* inst, Operand* newResult);
    void         replacePhiPredecessor(Block& block, size_t oldId, size_t newId);

    // Data operands only. PHI labels and branch targets belong to the CFG,
    // whereas return values and dynamic alloca lengths are ordinary SSA uses.
    template <class F>
    void forEachUse(Instruction* inst, F visit)
    {
        auto binary = [&](auto* op) {
            visit(op->lhs);
            visit(op->rhs);
        };
        switch (inst->opcode)
        {
            case Operator::LOAD: visit(static_cast<LoadInst*>(inst)->ptr); break;
            case Operator::STORE:
            {
                auto* store = static_cast<StoreInst*>(inst);
                visit(store->val);
                visit(store->ptr);
                break;
            }
            case Operator::ICMP: binary(static_cast<IcmpInst*>(inst)); break;
            case Operator::FCMP: binary(static_cast<FcmpInst*>(inst)); break;
            case Operator::ALLOCA:
                if (auto& count = static_cast<AllocaInst*>(inst)->elementCount) visit(count);
                break;
            case Operator::BR_COND: visit(static_cast<BrCondInst*>(inst)->cond); break;
            case Operator::CALL:
                for (auto& arg : static_cast<CallInst*>(inst)->args) visit(arg.second);
                break;
            case Operator::RET:
                if (auto& value = static_cast<RetInst*>(inst)->res) visit(value);
                break;
            case Operator::GETELEMENTPTR:
            {
                auto* gep = static_cast<GEPInst*>(inst);
                visit(gep->basePtr);
                for (auto& index : gep->idxs) visit(index);
                break;
            }
            case Operator::FPTOSI: visit(static_cast<FP2SIInst*>(inst)->src); break;
            case Operator::SITOFP: visit(static_cast<SI2FPInst*>(inst)->src); break;
            case Operator::ZEXT: visit(static_cast<ZextInst*>(inst)->src); break;
            case Operator::PHI:
                for (auto& incoming : static_cast<PhiInst*>(inst)->incomingVals) visit(incoming.second);
                break;
            default:
                if (isArithmetic(inst->opcode)) binary(static_cast<ArithmeticInst*>(inst));
                break;
        }
    }

    // Register identities are function-local. A replacement can be an
    // immediate, global or another register that is itself replaced later.
    class Replacements
    {
        std::vector<Operand*> values;

      public:
        void     add(Operand* from, Operand* to);
        Operand* resolve(Operand* value);
        void     apply(Function& function);
    };
}  // namespace ME

#endif
