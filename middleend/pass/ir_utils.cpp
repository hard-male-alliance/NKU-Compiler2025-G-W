#include <middleend/pass/ir_utils.h>
#include <type_traits>

namespace ME
{
    bool isArithmetic(Operator op)
    {
        switch (op)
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

    bool isScalarOp(Instruction* inst)
    {
        switch (inst->opcode)
        {
            case Operator::ICMP:
            case Operator::FCMP:
            case Operator::GETELEMENTPTR:
            case Operator::FPTOSI:
            case Operator::SITOFP:
            case Operator::ZEXT: return true;
            default: return isArithmetic(inst->opcode);
        }
    }

    // Keep the result field and the type used for cloning in one place.
    template <class F>
    static auto visitResult(Instruction* inst, F visit)
    {
        switch (inst->opcode)
        {
            case Operator::LOAD: return visit(static_cast<LoadInst*>(inst), &LoadInst::res);
            case Operator::STORE: return visit(static_cast<StoreInst*>(inst), nullptr);
            case Operator::ICMP: return visit(static_cast<IcmpInst*>(inst), &IcmpInst::res);
            case Operator::FCMP: return visit(static_cast<FcmpInst*>(inst), &FcmpInst::res);
            case Operator::ALLOCA: return visit(static_cast<AllocaInst*>(inst), &AllocaInst::res);
            case Operator::BR_COND: return visit(static_cast<BrCondInst*>(inst), nullptr);
            case Operator::BR_UNCOND: return visit(static_cast<BrUncondInst*>(inst), nullptr);
            case Operator::CALL: return visit(static_cast<CallInst*>(inst), &CallInst::res);
            case Operator::RET: return visit(static_cast<RetInst*>(inst), nullptr);
            case Operator::GETELEMENTPTR: return visit(static_cast<GEPInst*>(inst), &GEPInst::res);
            case Operator::FPTOSI: return visit(static_cast<FP2SIInst*>(inst), &FP2SIInst::dest);
            case Operator::SITOFP: return visit(static_cast<SI2FPInst*>(inst), &SI2FPInst::dest);
            case Operator::ZEXT: return visit(static_cast<ZextInst*>(inst), &ZextInst::dest);
            case Operator::PHI: return visit(static_cast<PhiInst*>(inst), &PhiInst::res);
            default:
                ASSERT(isArithmetic(inst->opcode));
                return visit(static_cast<ArithmeticInst*>(inst), &ArithmeticInst::res);
        }
    }

    Operand* resultOf(Instruction* inst)
    {
        return visitResult(inst, [](auto* op, auto field) -> Operand* {
            if constexpr (std::is_member_object_pointer_v<decltype(field)>) return op->*field;
            return nullptr;
        });
    }

    Instruction* cloneInstruction(Instruction* inst, Operand* newResult)
    {
        return visitResult(inst, [newResult](auto* op, auto field) -> Instruction* {
            auto* copy = new std::remove_pointer_t<decltype(op)>(*op);
            if constexpr (std::is_member_object_pointer_v<decltype(field)>) copy->*field = newResult;
            return copy;
        });
    }

    void replacePhiPredecessor(Block& block, size_t oldId, size_t newId)
    {
        for (auto* inst : block.insts)
        {
            if (inst->opcode != Operator::PHI) break;
            auto* phi = static_cast<PhiInst*>(inst);
            auto  it  = phi->incomingVals.find(getLabelOperand(oldId));
            if (it == phi->incomingVals.end()) continue;
            auto* value = it->second;
            phi->incomingVals.erase(it);
            phi->addIncoming(value, getLabelOperand(newId));
        }
    }

    void Replacements::add(Operand* from, Operand* to)
    {
        to = resolve(to);
        if (from == to) return;
        size_t id = from->getRegNum();
        if (values.size() <= id) values.resize(id + 1);
        values[id] = to;
    }

    Operand* Replacements::resolve(Operand* value)
    {
        while (value && value->getType() == OperandType::REG)
        {
            auto id = value->getRegNum();
            if (id >= values.size() || !values[id]) break;
            auto*& next = values[id];
            if (next->getType() != OperandType::REG) return next;
            auto parent = next->getRegNum();
            if (parent >= values.size() || !values[parent]) return next;
            next  = values[parent];
            value = next;
        }
        return value;
    }

    void Replacements::apply(Function& function)
    {
        if (values.empty()) return;
        for (auto& [id, block] : function.blocks)
            for (auto* inst : block->insts) forEachUse(inst, [&](Operand*& value) { value = resolve(value); });
    }
}  // namespace ME
