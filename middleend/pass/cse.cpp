#include <middleend/pass/cse.h>
#include <middleend/pass/analysis/dominfo.h>
#include <middleend/pass/ir_utils.h>
#include <algorithm>
#include <functional>
#include <unordered_map>
#include <vector>

namespace ME
{
    namespace
    {
        // Operands are interned. Only GEPs need more than two operands; borrow
        // the retained instruction's shape and indices instead of copying them.
        struct Expression
        {
            Operator       op;
            DataType       type;
            Operand*       lhs;
            Operand*       rhs      = nullptr;
            int            modifier = 0;
            const GEPInst* gep      = nullptr;

            bool operator==(const Expression& other) const
            {
                if (op != other.op || type != other.type || modifier != other.modifier || lhs != other.lhs ||
                    rhs != other.rhs)
                    return false;
                return !gep || (gep->dims == other.gep->dims && gep->idxs == other.gep->idxs);
            }
        };

        struct Hash
        {
            size_t operator()(const Expression& e) const
            {
                size_t hash = static_cast<size_t>(e.op);
                auto   mix  = [&](auto value) { hash = hash * 1000003 + std::hash<decltype(value)>{}(value); };
                mix(e.type);
                mix(e.modifier);
                mix(e.lhs);
                mix(e.rhs);
                if (e.gep)
                {
                    for (int dim : e.gep->dims) mix(dim);
                    for (auto* idx : e.gep->idxs) mix(idx);
                }
                return hash;
            }
        };

        Expression binary(Operator op, DataType dt, Operand* lhs, Operand* rhs, bool commutes, int predicate = 0)
        {
            if (commutes && std::less<Operand*>{}(rhs, lhs)) std::swap(lhs, rhs);
            return {op, dt, lhs, rhs, predicate};
        }

        Expression keyOf(Instruction* inst)
        {
            const auto op = inst->opcode;
            switch (op)
            {
                case Operator::ICMP:
                {
                    auto* cmp       = static_cast<IcmpInst*>(inst);
                    bool  symmetric = cmp->cond == ICmpOp::EQ || cmp->cond == ICmpOp::NE;
                    return binary(op, cmp->dt, cmp->lhs, cmp->rhs, symmetric, static_cast<int>(cmp->cond));
                }
                case Operator::FCMP:
                {
                    auto* cmp       = static_cast<FcmpInst*>(inst);
                    auto  c         = cmp->cond;
                    bool  symmetric = c == FCmpOp::OEQ || c == FCmpOp::ONE || c == FCmpOp::UEQ || c == FCmpOp::UNE ||
                                     c == FCmpOp::ORD || c == FCmpOp::UNO;
                    return binary(op, cmp->dt, cmp->lhs, cmp->rhs, symmetric, static_cast<int>(c));
                }
                case Operator::GETELEMENTPTR:
                {
                    auto* gep = static_cast<GEPInst*>(inst);
                    return {op, gep->dt, gep->basePtr, nullptr, static_cast<int>(gep->idxType), gep};
                }
                case Operator::ZEXT:
                {
                    auto* cast = static_cast<ZextInst*>(inst);
                    return {op, cast->from, cast->src, nullptr, static_cast<int>(cast->to)};
                }
                case Operator::FPTOSI: return {op, DataType::F32, static_cast<FP2SIInst*>(inst)->src};
                case Operator::SITOFP: return {op, DataType::I32, static_cast<SI2FPInst*>(inst)->src};
                default:
                {
                    auto* arith    = static_cast<ArithmeticInst*>(inst);
                    bool  commutes = op == Operator::ADD || op == Operator::MUL || op == Operator::BITXOR ||
                                    op == Operator::BITAND || op == Operator::FADD || op == Operator::FMUL;
                    return binary(op, arith->dt, arith->lhs, arith->rhs, commutes);
                }
            }
        }

        struct Leader
        {
            size_t   block;
            Operand* value;
        };

        Operand* identity(const Expression& e)
        {
            static auto* zero = getImmeI32Operand(0);
            static auto* one  = getImmeI32Operand(1);
            if (e.gep && e.gep->idxs.size() == 1 && e.gep->idxs[0] == zero) return e.lhs;
            // These are integer identities. IEEE floating-point operations
            // preserve distinctions such as NaN and the sign of a zero.
            if (e.type != DataType::I32) return nullptr;
            switch (e.op)
            {
                case Operator::ADD:
                    if (e.lhs == zero) return e.rhs;
                    if (e.rhs == zero) return e.lhs;
                    break;
                case Operator::SUB:
                    if (e.lhs == e.rhs) return zero;
                    if (e.rhs == zero) return e.lhs;
                    break;
                case Operator::MUL:
                    if (e.lhs == zero || e.rhs == zero) return zero;
                    if (e.lhs == one) return e.rhs;
                    if (e.rhs == one) return e.lhs;
                    break;
                case Operator::DIV:
                    if (e.rhs == one) return e.lhs;
                    break;
                case Operator::MOD:
                    if (e.rhs == one) return zero;
                    break;
                default: break;
            }
            return nullptr;
        }
    }  // namespace

    void CSEPass::runOnFunction(Function& function)
    {
        if (function.blocks.empty()) return;
        const auto&                                  dom = *Analysis::AM.get<Analysis::DomInfo>(function);
        std::unordered_map<Expression, Leader, Hash> leaders;
        Replacements                                 replacements;
        std::vector<size_t>                          pending{0};
        while (!pending.empty())
        {
            auto id = pending.back();
            pending.pop_back();
            const auto& children = dom.getDomTree()[id];
            pending.insert(pending.end(), children.begin(), children.end());

            auto& insts     = function.getBlock(id)->insts;
            auto  redundant = [&](Instruction* inst) {
                if (!isScalarOp(inst)) return false;
                forEachUse(inst, [&](Operand*& use) { use = replacements.resolve(use); });
                auto* result = resultOf(inst);
                auto  key    = keyOf(inst);
                if (auto* alias = identity(key))
                {
                    replacements.add(result, alias);
                    delete inst;
                    return true;
                }
                auto [it, inserted] = leaders.try_emplace(key, Leader{id, result});
                if (inserted) return false;

                // In dominator preorder, leaving a leader's subtree makes it
                // unavailable for the rest of the walk. No scope stack is needed.
                auto& leader = it->second;
                if (!dom.dominates(leader.block, id))
                {
                    leader = {id, result};
                    return false;
                }
                replacements.add(result, leader.value);
                delete inst;
                return true;
            };
            insts.erase(std::remove_if(insts.begin(), insts.end(), redundant), insts.end());
        }
        // Includes uses on PHI backedges encountered before their definitions.
        replacements.apply(function);
    }
}  // namespace ME
