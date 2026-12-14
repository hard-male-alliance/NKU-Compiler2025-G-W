#include <middleend/pass/dce.h>
#include <middleend/pass/analysis/dominfo.h>
#include <middleend/pass/ir_utils.h>
#include <middleend/pass/simplify_cfg.h>
#include <algorithm>
#include <climits>
#include <cstdint>
#include <optional>
#include <unordered_map>
#include <unordered_set>

namespace ME
{
    namespace
    {
        struct Site
        {
            Instruction* inst  = nullptr;
            size_t       block = 0;
        };

        struct LoopTest
        {
            size_t   body;
            Operand* lo;
            Operand* hi;
            bool     strict;
        };

        Operand* writtenAddress(Instruction* inst)
        {
            if (inst->opcode == Operator::STORE) return static_cast<StoreInst*>(inst)->ptr;
            if (inst->opcode != Operator::CALL) return nullptr;
            auto* call = static_cast<CallInst*>(inst);
            if (call->funcName != "llvm.memset.p0.i64" && call->funcName != "llvm.memmove.p0.p0.i64") return nullptr;
            if (call->args.back().second != getImmeI32Operand(0)) return nullptr;
            return call->args.front().second;
        }

        class Liveness
        {
            Function&                                           f;
            const Analysis::CFG&                                cfg;
            std::vector<Site>                                   defs;
            std::unordered_map<Instruction*, std::vector<Site>> writes;
            std::unordered_set<Instruction*>                    live;
            std::vector<Site>                                   pending;
            std::vector<bool>                                   visited;
            std::vector<int>                                    distance;
            DomAnalyzer                                         post;

            Site definition(Operand* value) const
            {
                if (value->getType() != OperandType::REG) return {};
                return defs[value->getRegNum()];
            }

            void mark(Site site)
            {
                if (site.inst && live.insert(site.inst).second) pending.push_back(site);
            }

            void markTerminator(size_t id) { mark({f.getBlock(id)->insts.back(), id}); }

            // A write to local storage becomes observable only if the address
            // reaches a live read, an escaping alias or a call. Treat all its
            // writes as implicit operands of the allocation when that happens.
            Instruction* localDestination(Instruction* inst) const
            {
                auto* ptr = writtenAddress(inst);
                if (!ptr) return nullptr;
                auto* dest = definition(ptr).inst;
                while (dest && dest->opcode == Operator::GETELEMENTPTR)
                    dest = definition(static_cast<GEPInst*>(dest)->basePtr).inst;
                return dest && dest->opcode == Operator::ALLOCA ? dest : nullptr;
            }

            void seed(Site site)
            {
                auto op = site.inst->opcode;
                if (op != Operator::CALL && op != Operator::STORE && op != Operator::RET) return;
                if (auto* dest = localDestination(site.inst))
                    writes[dest].push_back(site);
                else
                    mark(site);
            }

            int64_t step(PhiInst& phi, size_t latch) const
            {
                auto* update = definition(phi.incomingVals.at(getLabelOperand(latch))).inst;
                if (!update || (update->opcode != Operator::ADD && update->opcode != Operator::SUB)) return 0;
                auto* add = static_cast<ArithmeticInst*>(update);
                auto* lhs = add->lhs;
                auto* rhs = add->rhs;
                if (add->opcode == Operator::ADD && rhs == phi.res) std::swap(lhs, rhs);
                if (lhs != phi.res || rhs->getType() != OperandType::IMMEI32) return 0;
                int64_t delta = static_cast<ImmeI32Operand*>(rhs)->value;
                return add->opcode == Operator::SUB ? -delta : delta;
            }

            // Normalize the continuing edge to lo < hi or lo <= hi.
            std::optional<LoopTest> loopTest(size_t header, size_t latch, const Analysis::DomInfo& dom) const
            {
                auto* term = f.getBlock(header)->insts.back();
                if (term->opcode != Operator::BR_COND) return std::nullopt;
                auto* br   = static_cast<BrCondInst*>(term);
                auto* test = definition(br->cond).inst;
                if (!test || test->opcode != Operator::ICMP) return std::nullopt;
                auto* cmp = static_cast<IcmpInst*>(test);
                auto  op  = cmp->cond;
                if (cmp->dt != DataType::I32) return std::nullopt;
                auto* lo = cmp->lhs;
                auto* hi = cmp->rhs;
                if (op == ICmpOp::SGT || op == ICmpOp::SGE)
                    std::swap(lo, hi);
                else if (op != ICmpOp::SLT && op != ICmpOp::SLE)
                    return std::nullopt;
                bool strict = op == ICmpOp::SLT || op == ICmpOp::SGT;
                if (dom.dominates(labelId(br->trueTar), latch)) return LoopTest{labelId(br->trueTar), lo, hi, strict};
                return LoopTest{labelId(br->falseTar), hi, lo, !strict};
            }

            // All backedges must take the same side of one comparison and
            // move the same PHI toward a loop-invariant limit without wrapping.
            bool counted(size_t header, const std::vector<size_t>& latches, const Analysis::DomInfo& dom) const
            {
                auto test = loopTest(header, latches.front(), dom);
                if (!test || cfg.invG_id[test->body].size() != 1) return false;
                auto counter = definition(test->lo);
                bool up      = counter.inst && counter.block == header;
                if (!up) counter = definition(test->hi);
                if (!counter.inst || counter.block != header || counter.inst->opcode != Operator::PHI) return false;
                auto* bound = up ? test->hi : test->lo;
                auto  limit = definition(bound);
                if (limit.inst && dom.dominates(header, limit.block)) return false;

                int64_t room = test->strict ? 1 : 0;
                if (bound->getType() == OperandType::IMMEI32)
                {
                    int64_t value = static_cast<ImmeI32Operand*>(bound)->value;
                    room += up ? INT_MAX - value : value - INT_MIN;
                }
                for (auto latch : latches)
                {
                    if (!dom.dominates(test->body, latch)) return false;
                    auto delta = step(*static_cast<PhiInst*>(counter.inst), latch);
                    if (!up) delta = -delta;
                    if (delta <= 0 || delta > room) return false;
                }
                return true;
            }

            std::vector<int> findExits()
            {
                std::vector<int> exits;
                for (auto& [id, block] : f.blocks)
                {
                    if (!cfg.G_id[id].empty()) continue;
                    distance[id] = 0;
                    exits.push_back(id);
                }
                auto queue = exits;
                for (size_t i = 0; i < queue.size(); ++i)
                {
                    int id = queue[i];
                    for (auto pred : cfg.invG_id[id])
                    {
                        if (distance[pred] != -1) continue;
                        distance[pred] = distance[id] + 1;
                        queue.push_back(pred);
                    }
                }
                // Paths into closed, non-returning components (including the
                // tensor trap) must remain distinguishable from returning paths.
                for (auto& [id, block] : f.blocks)
                    if (distance[id] == -1) exits.push_back(id);
                return exits;
            }

            void controlDependence()
            {
                post.solve(cfg.graph(), findExits(), true);
                const auto&         dom = *Analysis::AM.get<Analysis::DomInfo>(f);
                std::vector<size_t> latches;
                for (auto& [id, block] : f.blocks)
                {
                    if (post.imm_dom[id] == -1) markTerminator(id);
                    latches.clear();
                    for (auto pred : cfg.invG_id[id])
                        if (dom.dominates(id, pred)) latches.push_back(pred);
                    if (latches.empty() || counted(id, latches, dom)) continue;
                    for (auto latch : latches) markTerminator(latch);
                }
            }

            void markIncoming(size_t from, size_t to)
            {
                const auto& controllers = post.dom_frontier[from];
                // If the other arm always returns to this branch, the exit
                // edge is taken once per loop entry. Only the outer controllers
                // select this PHI input; the iteration count is a separate use.
                if (post.imm_dom[from] != static_cast<int>(to) || !controllers.count(from)) return markTerminator(from);
                for (int id : controllers)
                    if (static_cast<size_t>(id) != from) markTerminator(id);
            }

            void propagate(Site site)
            {
                auto* inst = site.inst;
                forEachUse(inst, [&](Operand* use) { mark(definition(use)); });
                if (inst->opcode == Operator::ALLOCA)
                    for (auto write : writes[inst]) mark(write);
                // An incoming value is used on its predecessor edge. Its label
                // matters even when both input values are literal constants.
                if (post.dom_frontier.empty()) return;
                if (inst->opcode == Operator::PHI)
                    for (auto& incoming : static_cast<PhiInst*>(inst)->incomingVals)
                        markIncoming(labelId(incoming.first), site.block);
                if (visited[site.block]) return;
                visited[site.block] = true;
                for (int controller : post.dom_frontier[site.block]) markTerminator(controller);
            }

            bool sweep(Block& block)
            {
                auto& code = block.insts;
                auto  dead = [&](Instruction* inst) {
                    if (inst->isTerminator() || live.count(inst)) return false;
                    delete inst;
                    return true;
                };
                code.erase(std::remove_if(code.begin(), code.end(), dead), code.end());
                if (code.back()->opcode != Operator::BR_COND || live.count(code.back())) return false;
                // Choose an existing edge strictly closer to the exit. This
                // cannot create new PHI inputs or a new non-terminating cycle.
                auto* br = static_cast<BrCondInst*>(code.back());
                auto* target =
                    distance[labelId(br->trueTar)] == distance[block.blockId] - 1 ? br->trueTar : br->falseTar;
                code.back() = new BrUncondInst(target);
                delete br;
                return true;
            }

          public:
            explicit Liveness(Function& f)
                : f(f),
                  cfg(*Analysis::AM.get<Analysis::CFG>(f)),
                  defs(f.getMaxReg() + 1),
                  visited(cfg.G_id.size()),
                  distance(cfg.G_id.size(), -1)
            {}

            bool run()
            {
                bool branches = false;
                for (auto& [id, block] : f.blocks)
                {
                    branches |= block->insts.back()->opcode == Operator::BR_COND;
                    for (auto* inst : block->insts)
                        if (auto* def = resultOf(inst)) defs[def->getRegNum()] = {inst, id};
                }
                if (branches) controlDependence();
                for (auto& [id, block] : f.blocks)
                    for (auto* inst : block->insts) seed({inst, id});
                while (!pending.empty())
                {
                    auto site = pending.back();
                    pending.pop_back();
                    propagate(site);
                }
                bool changed = false;
                for (auto& [id, block] : f.blocks) changed |= sweep(*block);
                return changed;
            }
        };
    }  // namespace

    void DeadCodePass::runOnFunction(Function& f)
    {
        if (f.blocks.empty()) return;
        if (Liveness(f).run())
        {
            Analysis::AM.invalidate(f);
            SimplifyCFGPass().runOnFunction(f);
        }
    }
}  // namespace ME
