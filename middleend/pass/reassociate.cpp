#include <middleend/pass/reassociate.h>
#include <middleend/pass/ir_utils.h>
#include <cstdint>
#include <map>
#include <utility>

namespace ME
{
    namespace
    {
        struct Node
        {
            ArithmeticInst* def     = nullptr;
            size_t          uses    = 0;
            bool            removed = false;
        };

        ArithmeticInst* linear(Instruction* inst)
        {
            auto op = inst->opcode;
            if (op != Operator::ADD && op != Operator::SUB && op != Operator::MUL) return nullptr;
            auto* a = static_cast<ArithmeticInst*>(inst);
            if (a->dt != DataType::I32) return nullptr;
            if (op != Operator::MUL || a->lhs->getType() == OperandType::IMMEI32 ||
                a->rhs->getType() == OperandType::IMMEI32)
                return a;
            return nullptr;
        }

        // Plain i32 add/sub/mul form a ring modulo 2^32. Represent a maximal
        // single-use tree as a constant plus a weighted sum of SSA leaves.
        // Shared subexpressions, other blocks and non-linear ops stay atomic.
        class Sums
        {
            Function&         f;
            std::vector<Node> nodes;
            Replacements      replacements;

            std::vector<std::pair<Operand*, uint32_t>> pending;
            std::vector<size_t>                        members;
            std::map<size_t, uint32_t>                 terms;
            uint32_t                                   offset;

            void expand(ArithmeticInst& op, uint32_t weight)
            {
                if (op.opcode == Operator::MUL)
                {
                    auto* factor = op.lhs;
                    auto* value  = op.rhs;
                    if (factor->getType() != OperandType::IMMEI32) std::swap(factor, value);
                    pending.emplace_back(value, weight * static_cast<ImmeI32Operand*>(factor)->value);
                    return;
                }
                pending.emplace_back(op.lhs, weight);
                pending.emplace_back(op.rhs, op.opcode == Operator::SUB ? -weight : weight);
            }

            void collect(Operand* root)
            {
                offset = 0;
                terms.clear();
                members.clear();
                pending.emplace_back(root, 1);
                while (!pending.empty())
                {
                    auto [operand, weight] = pending.back();
                    pending.pop_back();
                    if (operand->getType() == OperandType::IMMEI32)
                    {
                        offset += weight * static_cast<ImmeI32Operand*>(operand)->value;
                        continue;
                    }
                    auto  id   = operand->getRegNum();
                    auto& node = nodes[id];
                    if (!node.def || (operand != root && node.uses != 1))
                    {
                        terms[id] += weight;
                        continue;
                    }
                    members.push_back(id);
                    expand(*std::exchange(node.def, nullptr), weight);
                }
            }

            bool cheaper() const
            {
                size_t pieces = offset != 0;
                for (auto [id, weight] : terms)
                    if (weight) pieces += weight == 1 ? 1 : 2;
                // One fewer addition than summands; non-unit weights cost a multiply.
                return pieces <= members.size();
            }

            void replace(Operand* root, std::deque<Instruction*>& output)
            {
                std::vector<Instruction*> code;
                auto                      emit = [&](Operator op, Operand* a, Operand* b) {
                    auto* dest = getRegOperand(f.getNewRegId());
                    code.push_back(new ArithmeticInst(op, DataType::I32, a, b, dest));
                    return dest;
                };
                Operand* sum = nullptr;
                for (auto [id, weight] : terms)
                {
                    if (!weight) continue;
                    Operand* value = getRegOperand(id);
                    if (weight != 1) value = emit(Operator::MUL, value, getImmeI32Operand(weight));
                    sum = sum ? emit(Operator::ADD, sum, value) : value;
                }
                if (sum && offset) sum = emit(Operator::ADD, sum, getImmeI32Operand(offset));
                replacements.add(root, sum ? sum : getImmeI32Operand(offset));
                output.insert(output.begin(), code.begin(), code.end());
                for (auto id : members) nodes[id].removed = true;
            }

            bool combine(ArithmeticInst& op, std::deque<Instruction*>& output)
            {
                auto& node = nodes[op.res->getRegNum()];
                if (!node.def) return node.removed;
                collect(op.res);
                if (!cheaper()) return false;
                replace(op.res, output);
                return true;
            }

            void rewrite(Block& block)
            {
                // A shrinking chain needs at least two operations and a terminator.
                if (block.insts.size() < 3) return;
                bool found = false;
                for (auto* inst : block.insts)
                {
                    auto* op = linear(inst);
                    if (!op) continue;
                    nodes[op->res->getRegNum()].def = op;
                    found                           = true;
                }
                if (!found) return;

                // Reverse order visits the root before its children. Each
                // collected definition is consumed once, even on a cost tie.
                std::deque<Instruction*> output;
                for (auto it = block.insts.rbegin(); it != block.insts.rend(); ++it)
                {
                    auto* op = linear(*it);
                    if (op && combine(*op, output))
                        delete op;
                    else
                        output.push_front(*it);
                }
                block.insts.swap(output);
            }

          public:
            explicit Sums(Function& f) : f(f), nodes(f.getMaxReg() + 1) {}

            void run()
            {
                auto count = [&](Operand* value) {
                    if (value->getType() == OperandType::REG) ++nodes[value->getRegNum()].uses;
                };
                for (auto& [id, block] : f.blocks)
                    for (auto* inst : block->insts) forEachUse(inst, count);
                for (auto& [id, block] : f.blocks) rewrite(*block);
                replacements.apply(f);
            }
        };
    }  // namespace

    void ReassociatePass::runOnFunction(Function& function) { Sums(function).run(); }
}  // namespace ME
