#include <middleend/pass/simplify_cfg.h>
#include <middleend/pass/analysis/cfg.h>
#include <middleend/pass/ir_utils.h>
#include <algorithm>
#include <unordered_map>

namespace ME
{
    namespace
    {
        void trim(Block& block)
        {
            auto& code = block.insts;
            auto  term = std::find_if(code.begin(), code.end(), [](auto* inst) { return inst->isTerminator(); });
            if (term == code.end()) return;
            ++term;
            for (auto it = term; it != code.end(); ++it) delete *it;
            code.erase(term, code.end());
        }

        bool foldBranches(Function& f)
        {
            bool changed = false;
            for (auto& [id, block] : f.blocks)
            {
                if (block->insts.empty()) continue;
                auto*& term = block->insts.back();
                if (term->opcode != Operator::BR_COND) continue;
                auto* br     = static_cast<BrCondInst*>(term);
                auto* target = br->trueTar;
                if (br->cond->getType() == OperandType::IMMEI32)
                    target = static_cast<ImmeI32Operand*>(br->cond)->value ? br->trueTar : br->falseTar;
                else if (br->trueTar != br->falseTar)
                    continue;
                term = new BrUncondInst(target);
                delete br;
                changed = true;
            }
            return changed;
        }

        struct Reachable
        {
            const Analysis::CFG& cfg;
            std::vector<size_t>  incoming;

            explicit Reachable(const Analysis::CFG& cfg) : cfg(cfg), incoming(cfg.G_id.size())
            {
                incoming[0] = 1;
                for (auto id : cfg.postorder)
                    for (size_t next : cfg.G_id[id]) ++incoming[next];
            }

            bool discardDeadBlocks(Function& f) const
            {
                if (cfg.postorder.size() == f.blocks.size()) return false;
                for (auto it = f.blocks.begin(); it != f.blocks.end();)
                {
                    if (incoming[it->first])
                    {
                        ++it;
                        continue;
                    }
                    delete it->second;
                    it = f.blocks.erase(it);
                }
                return true;
            }

            bool hasEdge(size_t from, size_t to) const
            {
                if (from >= incoming.size() || !incoming[from]) return false;
                const auto& edges = cfg.G_id[from];
                return std::find(edges.begin(), edges.end(), to) != edges.end();
            }
        };

        Operand* uniqueValue(PhiInst& phi, Replacements& replacements)
        {
            Operand* value = nullptr;
            for (auto& [label, operand] : phi.incomingVals)
            {
                auto* next = replacements.resolve(operand);
                if (next == phi.res) continue;
                if (value && value != next) return nullptr;
                value = next;
            }
            return value;
        }

        struct PhiWorklist
        {
            std::vector<PhiInst*>                               pending;
            std::unordered_map<Operand*, std::vector<PhiInst*>> users;
            Replacements                                        replacements;

            // A folded edge can disappear even while both endpoint blocks stay live.
            void collect(PhiInst* phi, size_t id, const Reachable& reachable)
            {
                pending.push_back(phi);
                auto& inputs = phi->incomingVals;
                for (auto it = inputs.begin(); it != inputs.end();)
                {
                    if (!reachable.hasEdge(labelId(it->first), id))
                    {
                        it = inputs.erase(it);
                        continue;
                    }
                    if (it->second->getType() == OperandType::REG) users[it->second].push_back(phi);
                    ++it;
                }
            }

            // Revisit dependent PHIs when a backedge value becomes a copy.
            bool solve()
            {
                bool changed = false;
                while (!pending.empty())
                {
                    auto* phi = pending.back();
                    pending.pop_back();
                    if (replacements.resolve(phi->res) != phi->res) continue;
                    auto* value = uniqueValue(*phi, replacements);
                    if (!value) continue;
                    replacements.add(phi->res, value);
                    changed = true;
                    auto it = users.find(phi->res);
                    if (it != users.end()) pending.insert(pending.end(), it->second.begin(), it->second.end());
                }
                return changed;
            }

            void eraseCopies(Block& block)
            {
                auto& code = block.insts;
                auto  end  = std::find_if(code.begin(), code.end(), [](auto* i) { return i->opcode != Operator::PHI; });
                auto  dead = [&](Instruction* inst) {
                    auto* result = static_cast<PhiInst*>(inst)->res;
                    if (replacements.resolve(result) == result) return false;
                    delete inst;
                    return true;
                };
                code.erase(std::remove_if(code.begin(), end, dead), end);
            }
        };

        bool simplifyPhis(Function& f, const Reachable& reachable)
        {
            PhiWorklist phis;
            for (auto& [id, block] : f.blocks)
            {
                for (auto* inst : block->insts)
                {
                    if (inst->opcode != Operator::PHI) break;
                    phis.collect(static_cast<PhiInst*>(inst), id, reachable);
                }
            }
            if (!phis.solve()) return false;
            phis.replacements.apply(f);
            for (auto& [id, block] : f.blocks) phis.eraseCopies(*block);
            return true;
        }

        void mergeInto(Function& f, Block& head, Block* tail)
        {
            auto& code = head.insts;
            delete code.back();
            code.pop_back();
            code.insert(code.end(), tail->insts.begin(), tail->insts.end());
            tail->insts.clear();
            forEachTarget(code.back(), [&](Operand* label) {
                replacePhiPredecessor(*f.getBlock(labelId(label)), tail->blockId, head.blockId);
            });
            f.blocks.erase(tail->blockId);
            delete tail;
        }

        // A conditional edge can bypass a single-predecessor jump block.
        // Keep a bridge when two paths would acquire the same PHI label.
        bool bypass(Function& f, size_t from, Operand*& edge, Operand* other, const Reachable& reachable)
        {
            auto* initial = edge;
            while (reachable.incoming[labelId(edge)] == 1)
            {
                auto* via = f.getBlock(labelId(edge));
                if (via->insts.size() != 1 || via->insts.front()->opcode != Operator::BR_UNCOND) break;
                auto* dest = static_cast<BrUncondInst*>(via->insts.front())->target;
                if (dest == other) break;
                replacePhiPredecessor(*f.getBlock(labelId(dest)), via->blockId, from);
                edge = dest;
                f.blocks.erase(via->blockId);
                delete via;
            }
            return initial != edge;
        }

        bool mergeChains(Function& f, const Reachable& reachable)
        {
            bool changed = false;
            // Reverse postorder sees the head of each single-entry chain
            // first, even when its labels are in reverse creation order.
            const auto& order = reachable.cfg.postorder;
            for (auto it = order.rbegin(); it != order.rend(); ++it)
            {
                auto  id   = *it;
                auto* head = f.getBlock(id);
                if (!head) continue;
                auto& code = head->insts;
                while (code.back()->opcode == Operator::BR_UNCOND)
                {
                    size_t next = labelId(static_cast<BrUncondInst*>(code.back())->target);
                    if (next == id || !next || reachable.incoming[next] != 1) break;
                    mergeInto(f, *head, f.getBlock(next));
                    changed = true;
                }
                if (code.back()->opcode != Operator::BR_COND) continue;
                auto* br = static_cast<BrCondInst*>(code.back());
                changed |= bypass(f, id, br->trueTar, br->falseTar, reachable);
                changed |= bypass(f, id, br->falseTar, br->trueTar, reachable);
            }
            return changed;
        }
    }  // namespace

    void SimplifyCFGPass::runOnFunction(Function& f)
    {
        if (f.blocks.empty()) return;
        for (auto& [id, block] : f.blocks) trim(*block);
        if (foldBranches(f)) Analysis::AM.invalidate(f);
        for (;;)
        {
            const auto& cfg = *Analysis::AM.get<Analysis::CFG>(f);
            Reachable   reachable(cfg);
            bool        removed = reachable.discardDeadBlocks(f);
            if (simplifyPhis(f, reachable) && foldBranches(f))
            {
                Analysis::AM.invalidate(f);
                continue;
            }
            if (mergeChains(f, reachable) || removed) Analysis::AM.invalidate(f);
            return;
        }
    }
}  // namespace ME
