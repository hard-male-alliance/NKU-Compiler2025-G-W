#include <middleend/pass/inline.h>
#include <middleend/module/ir_module.h>
#include <middleend/pass/analysis/analysis_manager.h>
#include <middleend/pass/ir_utils.h>
#include <algorithm>

namespace ME
{
    namespace
    {
        constexpr size_t MaxCalleeSize = 64;
        constexpr size_t CallerBudget  = 256;

        // The operand factory interns register and label numbers across functions.
        // Translate exactly once: an actual argument can itself be a callee key.
        using Names = std::unordered_map<Operand*, Operand*>;

        Names assignNames(Function& caller, Block& entry, const Function& callee, const CallInst& call)
        {
            Names       names;
            const auto& params = callee.funcDef->argRegs;
            names.reserve(params.size() + callee.blocks.size());
            for (size_t i = 0; i < params.size(); ++i) names.emplace(params[i].second, call.args[i].second);

            // Allocate all names before copying uses, including PHI backedges.
            for (auto& [id, block] : callee.blocks)
            {
                auto* dest = id == 0 ? &entry : caller.createBlock();
                names.emplace(getLabelOperand(id), getLabelOperand(dest->blockId));
                for (auto* inst : block->insts)
                    if (auto* def = resultOf(inst)) names.emplace(def, getRegOperand(caller.getNewRegId()));
            }
            return names;
        }

        Operand* translate(const Names& names, Operand* value)
        {
            if (!value || value->getType() != OperandType::REG) return value;
            return names.at(value);
        }

        Instruction* copyInstruction(Instruction* inst, const Names& names)
        {
            auto* result = translate(names, resultOf(inst));
            if (inst->opcode == Operator::PHI)
            {
                auto* phi  = static_cast<PhiInst*>(inst);
                auto* copy = new PhiInst(phi->dt, result);
                for (auto& [label, value] : phi->incomingVals)
                    copy->addIncoming(translate(names, value), names.at(label));
                return copy;
            }
            auto* copy = cloneInstruction(inst, result);
            forEachUse(copy, [&](Operand*& value) { value = translate(names, value); });
            forEachTarget(copy, [&](Operand*& label) { label = names.at(label); });
            return copy;
        }

        Block* inlineCall(
            Function& caller, Block& entry, const CallInst& call, const Function& callee, Replacements& values)
        {
            const auto                               names = assignNames(caller, entry, callee, call);
            std::vector<std::pair<Block*, Operand*>> returns;
            for (auto& [id, source] : callee.blocks)
            {
                auto* dest = caller.getBlock(labelId(names.at(getLabelOperand(id))));
                for (auto* inst : source->insts)
                {
                    if (inst->opcode == Operator::RET)
                        returns.emplace_back(dest, translate(names, static_cast<RetInst*>(inst)->res));
                    else
                        dest->insertBack(copyInstruction(inst, names));
                }
            }

            // Splice the caller's suffix directly after a unique return.
            if (returns.size() == 1)
            {
                if (call.res) values.add(call.res, returns.front().second);
                return returns.front().first;
            }
            auto* tail   = caller.createBlock();
            auto* result = call.res ? new PhiInst(call.retType, call.res) : nullptr;
            if (result) tail->insertFront(result);
            for (auto [block, value] : returns)
            {
                if (result) result->addIncoming(value, getLabelOperand(block->blockId));
                block->insertBack(new BrUncondInst(getLabelOperand(tail->blockId)));
            }
            return tail;
        }
    }  // namespace

    size_t InlinePass::inlineCost(const Function& function) const
    {
        size_t size    = 0;
        bool   returns = false;
        for (auto& [id, block] : function.blocks)
        {
            size += block->insts.size();
            if (size > MaxCalleeSize) return 0;
            for (auto* inst : block->insts)
            {
                // An in-loop call must not turn a callee's frame into repeated stack growth.
                if (inst->opcode == Operator::ALLOCA) return 0;
                if (inst->opcode == Operator::CALL && targets.count(static_cast<CallInst*>(inst)->funcName)) return 0;
                if (inst->opcode == Operator::RET) returns = true;
            }
        }
        return returns ? size : 0;
    }

    void InlinePass::runOnModule(Module& module)
    {
        if (module.functions.size() < 2) return;
        // SysY definitions precede uses. Publish each expanded leaf bottom-up;
        // a recursive cycle can never produce a leaf.
        for (auto* f : module.functions) targets.emplace(f->funcDef->funcName, Target{f, 0});
        for (auto* f : module.functions)
        {
            runOnFunction(*f);
            targets.at(f->funcDef->funcName).cost = inlineCost(*f);
        }
        targets.clear();
    }

    void InlinePass::runOnFunction(Function& function)
    {
        size_t       budget   = CallerBudget;
        const auto   firstNew = function.getMaxLabel();
        Replacements values;
        auto         candidate = [&](Instruction* inst) -> const Target* {
            if (inst->opcode != Operator::CALL) return nullptr;
            auto it = targets.find(static_cast<CallInst*>(inst)->funcName);
            if (it == targets.end() || !it->second.cost || it->second.cost > budget) return nullptr;
            return &it->second;
        };

        for (auto& [id, block] : function.blocks)
        {
            if (id >= firstNew || !budget) break;
            auto& insts = block->insts;
            auto  first = std::find_if(insts.begin(), insts.end(), candidate);
            if (first == insts.end()) continue;
            // Stream the original suffix once, even for many calls in one block.
            std::vector<Instruction*> suffix(first, insts.end());
            insts.erase(first, insts.end());
            auto* tail = block;
            for (auto* inst : suffix)
            {
                if (auto* target = candidate(inst))
                {
                    tail = inlineCall(function, *tail, *static_cast<CallInst*>(inst), *target->function, values);
                    budget -= target->cost;
                    delete inst;
                }
                else
                    tail->insertBack(inst);
            }
            if (tail == block) continue;
            const size_t oldId = id;
            forEachTarget(tail->insts.back(), [&](Operand* label) {
                replacePhiPredecessor(*function.getBlock(labelId(label)), oldId, tail->blockId);
            });
        }
        values.apply(function);
        if (budget != CallerBudget) Analysis::AM.invalidate(function);
    }
}  // namespace ME
